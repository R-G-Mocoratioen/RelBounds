# RelBounds：面向现代 C++ 的关系型抽象解释越界与冗余检查审计器项目规划

## 一、设计背景与工具定位

### 1. 现有工具在现代 C++ 越界检查中的局限

C++ 程序中数组与容器越界属于未定义行为，会直接引发内存破坏或安全漏洞。围绕这类问题，当前工程实践与开源生态已经发展出多类工具，但在处理现代 C++ 容器与多变量下标关系时，这些工具各自会遇到明显的精度或覆盖瓶颈：

- **编译器内置告警（如 GCC 与 Clang 的 `-Warray-bounds`）**：编译器在编译期主要针对长度已知的原生数组和常量下标给出告警。当下标来自循环变量、运行时输入或容器长度关系时，编译器往往无法在编译期完成判定。
- **动态检测与标准库硬化模式（如 AddressSanitizer、UBSan、`-D_GLIBCXX_ASSERTIONS`、`-D_LIBCPP_HARDENING_MODE`）**：这类手段会在程序运行时拦截越界访问，但只能检出测试用例实际执行到的路径，未覆盖分支里的缺陷会遗漏。此外，在热循环中持续执行边界检查会引入额外的运行开销。
- **Clang Static Analyzer（`security.ArrayBound` 检查器）与 Cppcheck**：Clang Static Analyzer 基于路径敏感的符号执行，对循环通常只展开有限步数，难以归纳出对任意循环长度都成立的不变量，对 `std::vector` 内部动态堆分配与三指针结构的建模也不完整。Cppcheck 侧重语法模式与轻量值流分析，面对需要同时关联多个变量的不等式（例如双指针 `l < r`、反向遍历 `j = n - 1 - i` 以及多容器长度耦合 `a.size() == b.size()`）时，常会出现漏报或误报。
- **基于 LLVM IR 的开源抽象解释器（如 NASA IKOS 与 SeaHorn/Clam）**：这类工具已经实现了区间、差分约束和八角形等关系型抽象域，在分析 C 语言原生数组代码时表现成熟。然而它们工作在编译后的 LLVM IR 层面，分析 `std::vector<T>` 等 C++ 模板容器时会遭遇三类底层障碍。首先，`v.size()` 编译后会生成 `ptrtoint` 指针转整数指令以及按元素大小 `sizeof(T)` 做的算术右移（例如对 `vector<int>` 除以 4），内存域在遇到 `ptrtoint` 时往往只能保守放宽，即便还原出同基址字节偏移差，单位系数的八角形域也无法直接表达 $\text{offset}(\text{finish}) - \text{offset}(\text{start}) = 4 \cdot \text{size}$ 这种带系数线性关系。其次，`push_back` 编译后的扩容路径 `_M_realloc_insert` 包含动态分配新堆块、元素拷贝与释放旧块，按分配点区分内存对象的堆抽象容易将多次扩容合并到同一抽象对象上并触发弱更新，冲掉容器长度与底层缓冲区字节数之间的联系。最后，标准库模板展开会引入大量 `invoke` 与 `landingpad` 异常控制流，显著增大变量规模并拖慢关系域闭包收敛。

### 2. RelBounds 的目标与能力边界

`RelBounds` 直接构建在 Clang 抽象语法树（AST）与控制流图（CFG）层面，绕过标准库模板的底层展开，把原生数组、动态堆数组、指针算术以及常见 STL 容器和视图（`std::array`、`std::vector`、`std::span`、`std::string`、`std::string_view`）统一映射到同一套关系型抽象解释引擎中。工具在一次分析中同时完成两项审计任务：

- **静态越界审计**：自动检查所有数组下标、容器访问（`operator[]`、`.at()`、`.front()`、`.back()`）与指针偏移是否满足 $0 \le \text{index} < \text{length}$，并将每个访问点划分为必然安全、必然越界或无法证明三类，同时展示该程序点推导出的变量关系不变量。
- **冗余边界检查审计**：识别恒成立的运行时边界检查（包括 `.at()` 调用以及显式编写的 `if (i < v.size())` 防御分支），列出在所有可达路径上都不会触发异常或报错的检查点，为开发者消除冗余检查、降低标准库硬化开销提供可验证的依据。

`RelBounds` 全程在纯数值抽象域内部完成不动点计算，不调用外部 SAT/SMT 求解器，因此工具部署轻量且单函数分析速度快。当下标表达式出现非常量相乘的非线性运算（例如 `a[i * cols + j]` 且 `cols` 为未知运行时参数），或者指针指向关系涉及复杂的多级堆别名时，线性关系域会将对应变量关系保守放宽为无界，相关访问点会被归入无法证明一类。

---

## 二、理论背景与实现架构

`RelBounds` 的整体流水线分为四层：Clang 语义前端将 C++ 源码转换为保留容器语义的数值中间表示 `RelIR`；多层次关系型抽象域提供精确的数值运算与格操作；过程内与过程间不动点引擎完成函数内循环归纳与跨函数摘要传递；审计模块基于最终收敛的抽象状态生成越界与冗余检查报告。

### 1. C++ 容器语义提升与幽灵变量建模

为避免解析 `<vector>` 等标准库内部实现，`RelBounds` 在将 Clang AST 与 Clang CFG 翻译为内部中间表示 `RelIR` 时，为每个数组、堆缓冲区、容器对象和视图引入一组**幽灵变量**。幽灵变量是源码中并不显式存在、由分析器自动维护的逻辑整数变量，用来追踪内存对象的尺寸与偏移属性：

- 对原生数组 `T a[N]` 与 `std::array<T, N>`，绑定常量长度维度 `len(a) == N`。
- 对 `new T[n]` 或 `malloc(n * sizeof(T))` 分配的指针 `p`，记录分配长度维度 `alloc(p) == n` 与当前偏移维度 `offset(p) == 0`，指针算术 `q = p + k` 会转化为 `alloc(q) == alloc(p)` 且 `offset(q) == offset(p) + k`。
- 对 `std::vector` 与 `std::string`，同时维护当前元素个数 `size(v)` 与已分配容量 `cap(v)` 两个维度，并保持不变式 $0 \le \text{size}(v) \le \text{cap}(v)$。
- 对 `std::span` 与 `std::string_view`，维护视图长度 `len(s)`。当程序通过 `std::span s(v)` 构造视图时，分析器直接注入等式约束 `len(s) == size(v)`；当程序调用 `s.subspan(off, cnt)` 时，注入 `len(sub) == cnt` 并生成边界检查义务。

借助幽灵变量，常见容器成员函数会被直接翻译为精确的数值转移规则：调用 `v.push_back(x)` 会使 `size(v)` 加 1；调用 `v.resize(n)` 会将 `size(v)` 设为 `n`；调用 `v.clear()` 会将 `size(v)` 归零。特别是调用 `v.reserve(n)` 时，分析器只会添加 `cap(v) >= n` 的约束，不会修改 `size(v)`。如果在 `v.reserve(n)` 之后立刻执行 `v[0] = 1`，分析器会发现此时 `size(v) == 0`，从而直接捕获这一常见的容器误用缺陷。

针对 C++ 源码中频繁出现的三变量线性子表达式与位运算模式，前端翻译阶段同时包含两项轻量提升：为分支守卫与赋值里反复出现的线性组合（例如区间动态规划循环条件中的 `l + len <= n`）引入局部辅助维度 `end = l + len`，使双变量关系域能够衔接三变量约束；为只读小型常量数组（例如网格搜索的方向表 `dx[4] = {-1, 1, 0, 0}`）记录其元素取值区间，以便后续分析 `nx = x + dx[d]` 的边界变化。

### 2. 多层次关系型抽象域与归约积

为了在保证分析速度的前提下覆盖多变量下标、常数倍率缩放与步长同余约束，`RelBounds` 自行实现了一套组合式数值抽象域，由**区间域**、**同余域**与**变量分簇 TVPI 域**通过**归约积（Reduced Product）**协同工作（同时保留轻量八角形域作为消融对比基线）：

- **区间域（Interval）**：为每个变量记录上下界 $[l, u]$（端点可为 $-\infty$ 或 $+\infty$），负责快速维护单变量的取值范围与常量传播。
- **同余域（Congruence）**：采用 Granger 标准同余域，为每个变量动态维护一对非负整数模数与余数 $(m, r)$，表示同余类 $m\mathbb{Z} + r$。模数 $m$ 不受固定小常数限制，可取 64 位整数范围内的任意非负整数：当 $m = 0$ 时表示精确常量 $\{r\}$；当 $m = 1$ 时表示全整数集 $\top = \mathbb{Z}$；当 $m > 1$ 时表示 $x \equiv r \pmod m$。合并运算（Join）通过求最大公约数 $\gcd(m_1, m_2, |r_1 - r_2|)$ 完成，求交运算（Meet）通过扩展欧几里得算法与中国剩余定理求解（无解时返回底元 $\bot$）。每次合并都会令模数变为更小的正因子，任意上升链的长度至多为 $O(\log m)$，因此同余域天然满足有限上升链条件，迭代过程不需加宽即可保证终止。
- **双变量线性不等式域（TVPI）与变量分簇（Variable Packing）**：传统八角形域只允许系数为 $\pm 1$ 的不等式 $\pm x \pm y \le c$，面对算法与容器代码中常见的倍率关系（例如无向图边数组长度 `2 * m`、二叉堆下标 `2 * u + 1` 以及步长数组 `k * i + off < k * n`）时会因系数超过 1 而失效。**TVPI 域（Two Variables Per Inequality）**将约束推广到任意带整数系数的双变量线性不等式 $a x + b y \le c$（$a, b, c \in \mathbb{Z}$），从而把区间域、差分域和八角形域统一囊括为特例。在纯 C++ 实现上，TVPI 直接对簇内每对变量 $(x, y)$ 维护一个按极角有序排列的**二维半平面凸多边形**，全程不需要外部线性规划或 SMT 求解器，并利用 $O(k)$ 复杂度的平面半平面交自动剔除冗余不等式；对三元组 $(x, y, z)$ 执行**平面传递闭包**时，通过消去公共变量 $y$（双变量 Fourier-Motzkin 消元）推导出 $(x, z)$ 之间的隐含线性关系，并对整数变量执行格点收紧（例如将 $2x \le 5$ 收紧为 $x \le 2$）。为控制变量对数量，引擎引入**变量分簇**机制：按赋值与分支条件中的变量共现关系，将整函数变量划分为若干互不耦合的小簇，每簇通常只含几个到十几个变量并各自维护独立的 TVPI 投影表，仅在语句跨簇关联时合并对应小簇，从而在大函数上保持良好性能。
- **归约积协同收紧与位运算/取模语义**：归约积算子在每次状态更新后，令区间域、同余域与 TVPI 域相互交换信息来收紧边界。例如当 TVPI 推导出 $x \le 2n$ 且同余域知道 $x \equiv 1 \pmod 2$、$2n \equiv 0 \pmod 2$ 时，归约算子可直接把整数上界收紧为 $x \le 2n - 1$。在此基础上，归约层针对 C++ 算法代码中高频出现的位运算与取模操作提供精确转移规则：
  1. **向零截断取模（`%`）**：依据被除数在区间域中的符号保留负数余数范围（例如当 `i == 0` 时，`(i - 1) % 2` 的结果区间包含 `-1`），从而直接暴露滚动数组负下标缺陷。
  2. **按位异或与移位（`^ 1`、`& 1`、`>> 1`、`x & -x`）**：当区间与 TVPI 给出 $0 \le e \le U - 1$ 且同余域证明上界 $U \equiv 0 \pmod 2$（即 $U$ 为偶数）时，归约规则可直接推出 $0 \le (e \oplus 1) \le U - 1$，由此在纯抽象域内严格证明网络流反向边 `e ^ 1` 与非递归线段树兄弟节点 `p ^ 1` 的访问安全性；对中点计算 `(l + r) >> 1`，在 $l \le r - 1$ 条件下直接保序推出 $l \le \text{mid} \le r - 1$；对树状数组低位运算 `x & -x`，在 $x \ge 1$ 条件下推出 $1 \le (x \mathbin{\&} -x) \le x$。

### 3. 过程内不动点求解、阈值加宽与有界迹划分

在单个函数的 `RelIR` 控制流图上，引擎采用基于工作表的混沌迭代求解每个程序点的抽象状态。区间域和 TVPI 域的格高度无限，循环迭代可能无法在有限步内停机，因此求解器在循环头采用三项精度保护策略：

1. **延迟加宽（Delayed Widening）**：循环头在前 $k$ 次（默认 $k = 2$）迭代中只做精确合并（Join），让迭代次数很少的小循环有机会自然收敛；若超过 $k$ 次迭代仍未稳定，求解器便改用加宽算子推动迭代在有限步内停机。
2. **阈值加宽（Widening with Thresholds）**：在迭代开始前，自动扫描当前函数的分支条件、数组常量尺寸与容器长度表达式，收集候选阈值集合（例如 `0`、`1`、`N`、`size(v)`）。TVPI 域在执行平面多边形加宽时，保留新旧状态共同满足的半平面约束，并将发生外推的边界优先吸附到阈值集合中大于当前值的最小候选约束，避免边界过早退化为正负无穷。
3. **下降变窄（Narrowing）**：加宽收敛得到安全上近似后，引擎再沿控制流执行固定轮数（默认 2 轮）的变窄迭代，利用循环退出条件把加宽时过度放宽的边界往回拉紧。

此外，C++ 代码经常先用布尔变量记录检查结果（例如 `bool found = false; int pos = -1; ... if (found) use(a[pos]);`）。如果在条件汇合处直接合并抽象状态，`found == true` 与 `0 <= pos < size(a)` 之间的关联就会丢失。为此，引擎支持**有界迹划分（Bounded Trace Partitioning）**：为每个程序点按有限深度的近期分支路径（默认深度 2）分开维护多份抽象状态，直到离开相关作用域或达到上限后再合并，从而保留分支间的路径相关性。

### 4. 纯关系域的过程间函数摘要

为了跨函数保留长度、计数器与下标关系，工具实现了不依赖外部求解器的**两阶段纯关系过程间分析**：

- **阶段一：自底向上构造关系摘要**。调用图构建器首先提取翻译单元内的函数调用关系，并用 Tarjan 算法将其划分为强连通分量（SCC），按被调函数优先的逆拓扑序逐个求解。分析函数 `f` 时，系统为每个整数参数、引用输出参数以及传入容器的幽灵长度创建一份只读的入口副本变量（如 `x_in`、`tot_in`、`size_in(v)`），在函数入口施加等式 `x == x_in`、`tot == tot_in` 与 `size(v) == size_in(v)`。函数体求解收敛后，对出口状态执行 TVPI 平面传递闭包，再通过双变量消元（`forget` 操作）投影掉所有局部变量，仅保留入口副本、出口参数、返回值与容器前后长度之间的 TVPI 约束与同余约束。例如对链式前向星加边函数 `add_edge(..., int& tot, ...)`，投影后可直接得到摘要 $\text{tot}_{\text{out}} = \text{tot}_{\text{in}} + 1$；对截断函数 `clamp_index(i, n)`，投影后可得 $0 \le \text{ret} \le n_{\text{in}} - 1$。遇到递归函数构成的 SCC（例如递归归并排序）时，引擎在摘要空间上执行迭代加宽直至摘要收敛。
- **阶段二：调用点实例化与自顶向下上下文传播**。当主调函数执行 `y = f(a)` 时，分析器将 `f` 的摘要变量重命名为临时变量，把实参与入口副本绑定（`a_in == a`），将摘要约束与调用点当前状态求交（Meet）并执行闭包，最后投影掉临时变量，即可把被调函数的返回值范围、引用参数增量与容器长度变化精确带回主调函数。全部自底向上摘要计算完成后，引擎再做一轮自顶向下的上下文传播，把所有调用点共同满足的前置条件合并后注入被调函数入口重新验证，避免依赖调用方保证前置条件的内部辅助函数或递归函数产生误报。

### 5. 越界与冗余检查审计规则

在不动点收敛后的每个检查点，审计器基于当前抽象状态 $S$ 执行纯抽象域蕴含查询：

- **索引访问审计**：针对安全条件 $P_{\text{safe}} \equiv (\text{idx} \ge 0) \land (\text{idx} - \text{len} \le -1)$，系统将每个访问点归入三类结果之一：
  - **`PROVED_SAFE`（必然安全）**：抽象状态 $S$ 直接蕴含 $\text{idx} \ge 0$ 与 $\text{idx} - \text{len} \le -1$。
  - **`PROVED_OOB`（必然越界）**：将 $P_{\text{safe}}$ 加入 $S$ 求交后得到空集（底元 $\bot$），表明该可达路径上的访问必然越界。
  - **`UNPROVEN`（无法证明）**：状态 $S$ 既不能推出安全条件，与安全条件求交也不为空；此时审计器会输出当前推导出的上下界与关键线性关系以辅助排查。
- **冗余检查审计**：针对 `v.at(idx)` 以及形态为 `if (idx < v.size())` 或 `if (idx >= v.size())` 的显式保护条件，将越界分支条件 $P_{\text{fail}} \equiv (\text{idx} < 0) \lor (\text{idx} \ge \text{len})$ 分别与当前状态 $S$ 求交。若两支求交结果均为空集，说明该检查在所有可达执行下恒不触发越界处理，将其标记为 `REDUNDANT_CHECK`。

---

## 三、预计引入的外部工具

项目坚持轻量、纯 C++ 自包含原则，不引入任何外部 SAT/SMT 求解器或复杂第三方数学库，所需工具与开源依赖如下：

| 工具/依赖                        | 最低版本    | 在项目中的具体用途                                                                                           |
| -------------------------------- | ----------- | ------------------------------------------------------------------------------------------------------------ |
| **LLVM / Clang LibTooling**      | 18.0        | 提供 C++17/20 前端解析、`compile_commands.json` 编译数据库加载、AST 遍历、Clang CFG 构建与精确源码行列号映射 |
| **CMake & Ninja**                | CMake 3.20+ | 管理项目多模块构建、依赖查找与测试目标编排                                                                   |
| **nlohmann/json**                | 3.11+       | 序列化结构化 JSON 分析结果与标准 SARIF 2.1.0 报告                                                            |
| **GoogleTest**                   | 1.14+       | 编写抽象域代数性质、TVPI 平面闭包与端到端 C++ 案例的自动化单元测试                                           |
| **Docker / WSL2 (Ubuntu 24.04)** | —           | 提供一键复现的 Linux + Clang-18 开发、编译与评测容器环境（可按需安装 Cppcheck / CSA / IKOS 做对照评测）      |
| **Graphviz（可选）**             | 2.43+       | 将工具导出的 `.dot` 控制流不变量图与调用图渲染为 SVG/PNG 图片                                                |

---

## 四、预计实现的文件结构

项目代码组织在 [project](file:///d:/pku/第七学期/软件分析技术/project) 目录下，预计总代码量约 **6,500–8,500 行 C++20**（不含测试样例），各目录与核心文件职责如下：

```text
project/
├── CMakeLists.txt                       # 顶层构建脚本，配置 LLVM/Clang、GoogleTest 与安装目标
├── Dockerfile                           # Ubuntu 24.04 + LLVM-18 一键构建与运行环境
├── README.md                            # 快速上手说明、构建步骤与命令行参考
├── docs/
│   └── report.md                        # 完整项目技术报告（原理、架构、消融与对比评测）
├── include/relbounds/                   # 公共头文件（与 src/ 目录一一对应）
└── src/
    ├── main.cpp                         # CLI 参数解析、编译数据库接入与主流程调度
    ├── ir/
    │   ├── RelIR.h / .cpp               # 内部数值 IR 定义（变量、幽灵变量、线性子表达式、语句、CFG）
    │   └── ContainerModel.h / .cpp      # 原生数组、堆指针与 STL 容器/视图的幽灵变量语义规则表
    ├── frontend/
    │   ├── ClangFrontend.h / .cpp       # Clang ASTConsumer 与 CFG 翻译器，将 C++ 函数提升为 RelIR
    │   └── CallGraphBuilder.h / .cpp    # 跨函数调用图构建与 Tarjan 强连通分量（SCC）分解
    ├── domain/
    │   ├── AbstractDomain.h             # 抽象域统一虚基类接口（格运算、赋值、条件、投影、蕴含）
    │   ├── IntervalDomain.h / .cpp      # 扩展整数区间域及其四则运算、比较收紧与加宽变窄
    │   ├── CongruenceDomain.h / .cpp    # Granger 动态模数同余域（GCD 合并、CRT 求交、符号取模）
    │   ├── PlanarPoly.h / .cpp          # 二维半平面凸多边形表示、极角规约、平面交/并与整数格点收紧
    │   ├── TvpiDomain.h / .cpp          # TVPI 关系域核心（平面传递闭包、双变量消元、阈值加宽与投影）
    │   ├── PackedTvpi.h / .cpp          # 变量分簇引擎（动态建簇、跨簇合并、独立簇闭包）
    │   ├── OctagonDBM.h / .cpp          # 八角形差分约束矩阵基线域（用于消融实验对比 TVPI 增益）
    │   └── ReducedProduct.h / .cpp      # 区间、同余与分簇 TVPI 域的归约积及位运算/取模协同规则
    ├── analysis/
    │   ├── FixpointEngine.h / .cpp      # 过程内工作表引擎（延迟加宽、阈值收集、变窄、有界迹划分）
    │   ├── SummaryManager.h / .cpp      # 过程间关系摘要生成（入口副本+投影）、调用实例化与递归收敛
    │   ├── TopDownRefiner.h / .cpp      # 自顶向下调用上下文前置条件传播器
    │   └── BoundsAuditor.h / .cpp       # 越界安全义务判定与 .at()/显式分支冗余检查审计器
    └── report/
        ├── DiagnosticPrinter.h / .cpp   # 终端源码定位诊断输出与不变量格式化展示
        ├── SarifExporter.h / .cpp       # JSON 与 SARIF 2.1.0 报告生成器
        └── DotExporter.h / .cpp         # 带程序点关系不变量的 CFG Graphviz 导出器
└── tests/
    ├── unit/                            # GoogleTest 单元测试（平面凸包、TVPI 闭包、同余归约、分簇与摘要）
    ├── cases/                           # 50+ 个带预期注解的 C++ 基础语义回归测试文件
    └── cp_benchmarks/                   # Level 1–8 算法竞赛 C++ 渐进基准套件与开源工具横向对比脚本
```

---

## 五、预计用法、Demo 展示与测试方案

### 1. 构建与命令行用法

在 WSL2 或 Docker 容器中配置好 LLVM-18 环境后，可执行以下命令完成构建：

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

构建完成后，可通过三种常见方式调用 `relbounds`：

```bash
# 1. 分析单个 C++20 源文件（开启过程间摘要与冗余检查审计）
./build/relbounds cp_demo.cpp --interproc --audit-redundant -- -std=c++20

# 2. 接入 CMake 工程的编译数据库进行多文件项目分析，并导出 SARIF 报告
./build/relbounds -p target_repo/build/compile_commands.json target_repo/src/*.cpp \
    --interproc --trace-depth=2 --format=sarif -o report.sarif

# 3. 切换抽象域开展精度消融实验，或导出程序点关系不变量与 CFG 图
./build/relbounds cp_demo.cpp --domain=product --dump-invariants --dump-dot=cfg.dot -- -std=c++20
```

其中 `--domain` 支持 `interval`、`octagon`、`tvpi` 与 `product`（默认，即分簇 TVPI + 同余域 + 区间域归约积）四种模式，方便量化对比各层抽象域的精度和耗时。

### 2. 算法竞赛端到端 Demo 示例

算法竞赛 C++ 代码高度自包含，却密集包含运行时长度 `n`、`std::vector` 容器操作、多变量下标耦合、位运算技巧与隐蔽的边界错误。以下 `cp_demo.cpp` 选取了四段典型的竞赛代码，涵盖现有开源静态分析工具难以处理的真实缺陷与安全证明：

```cpp
#include <cstddef>
#include <vector>

// 场景 1：链式前向星加边辅助函数（跨函数修改计数器 tot）
void add_edge(int u, int v, int& tot,
              std::vector<int>& head, std::vector<int>& to, std::vector<int>& nxt) {
    to[tot] = v;
    nxt[tot] = head[u];
    head[u] = tot++;
}

void build_undirected_graph_buggy(int n, int m, const std::vector<int>& us, const std::vector<int>& vs) {
    if (n <= 0 || m <= 1) return;
    if ((int)us.size() < m || (int)vs.size() < m) return;
    std::vector<int> head(n + 1, -1);
    std::vector<int> to(m + 1), nxt(m + 1); // 经典 Bug：无向图边数组忘乘 2，只开了 m + 1
    int tot = 0;
    for (int i = 0; i < m; ++i) {
        int u = us[i], v = vs[i];
        if (u >= 1 && u <= n && v >= 1 && v <= n) {
            add_edge(u, v, tot, head, to, nxt);
            add_edge(v, u, tot, head, to, nxt); // 循环结束时 tot 可达 2 * m - 1 > m
        }
    }
}

// 场景 2：Dinic 最大流反向边 e ^ 1 安全性证明（偶数容量 2 * m 下的位异或封闭性）
int reverse_edge_cap_safe(int m, int e, const std::vector<int>& cap) {
    if (m <= 0 || (int)cap.size() != 2 * m) return 0;
    if (e >= 0 && e < 2 * m) {
        return cap.at(e ^ 1); // 预期：PROVED_SAFE + REDUNDANT_CHECK
    }
    return 0;
}

// 场景 3：手写二分查找（循环内 a.at(mid) 冗余检查与循环外 a[l] 越界）
int binary_search_buggy(const std::vector<int>& a, int target) {
    int n = (int)a.size();
    if (n <= 0) return -1;
    int l = 0, r = n;
    while (l < r) {
        int mid = (l + r) >> 1;
        if (a.at(mid) < target) l = mid + 1; // 预期：PROVED_SAFE + REDUNDANT_CHECK
        else r = mid;
    }
    return a[l] == target ? l : -1; // 经典 Bug：未检查 l < n，目标不存在时 l == n 越界
}

// 场景 4：动态规划滚动数组负数取模陷阱
int rolling_dp_buggy(int n, int W) {
    if (n <= 0 || W <= 0) return 0;
    std::vector<int> dp0(W + 1, 0), dp1(W + 1, 0);
    std::vector<int>* dp[2] = { &dp0, &dp1 };
    for (int i = 0; i < n; ++i) {
        int prev = (i - 1) % 2; // 经典 Bug：i == 0 时 -1 % 2 == -1，导致负下标越界
        (*dp[i & 1])[0] = (*dp[prev])[0];
    }
    return (*dp[(n - 1) & 1])[0];
}
```

运行 `./build/relbounds cp_demo.cpp --interproc --audit-redundant -- -std=c++20` 后，终端预计输出如下诊断结果：

```text
[Summary] add_edge(u, v, tot, head, to, nxt) -> { tot_out == tot_in + 1, req: 0 <= tot_in < size(to), 0 <= u < size(head) }

cp_demo.cpp:22:13: warning: [UNPROVEN / POTENTIAL_OOB] call to add_edge may exceed size(to)
  invariants: { m >= 2, size(to) == m + 1, 0 <= i <= m - 1, tot <= 2*i + 1, tot <= 2*m - 1 }
  hint: upper bound of tot (2*m - 1) exceeds size(to) - 1 (m) when m >= 2.

cp_demo.cpp:31:16: note: [PROVED_SAFE] [REDUNDANT_CHECK] cap.at(e ^ 1) is always in bounds
  invariants: { size(cap) == 2*m, size(cap) == 0 (mod 2), 0 <= e <= 2*m - 1, 0 <= (e ^ 1) <= size(cap) - 1 }

cp_demo.cpp:43:13: note: [PROVED_SAFE] [REDUNDANT_CHECK] a.at(mid) is always in bounds
  invariants: { 0 <= l <= r - 1, r <= size(a), l <= mid <= r - 1, 0 <= mid <= size(a) - 1 }

cp_demo.cpp:46:12: warning: [UNPROVEN / POTENTIAL_OOB] a[l] may access out of bounds at loop exit
  invariants: { l == r, 0 <= l <= size(a) }
  hint: l can reach size(a) when all elements are smaller than target.

cp_demo.cpp:56:29: error: [PROVED_OOB] definite negative index on dp[prev] in first iteration
  invariants: { i == 0 => prev == -1 (truncating modulo), len(dp) == 2 }

=== Audit Summary (cp_demo.cpp) ===
  Checked accesses : 12 (PROVED_SAFE: 9, PROVED_OOB: 1, POTENTIAL_OOB: 2)
  Bounds checks    : 2  (REDUNDANT_CHECK: 2, NECESSARY_CHECK: 0)
  Elapsed time     : 21.8 ms
```

### 3. 渐进式算法竞赛基准套件（Level 1–8）

除了上述综合 Demo，项目将在 `tests/cp_benchmarks/` 下构建一套覆盖从入门到高难的 8 级算法竞赛 C++ 评测套件。每个级别均包含“含真实竞赛缺陷的错误版”与“修复后的安全版”，用来直观展示现有开源工具的盲区以及 `RelBounds` 各项核心机制的实际作用：

| 级别 | 竞赛算法主题 | 典型竞赛 Bug 与待证安全性质 | `RelBounds` 起作用的核心机制 |
|---|---|---|---|
| **Level 1** | 前缀和与差分数组 | 差分 `diff[r + 1]` 忘开 `n + 1`；前缀和 `pref[l - 1]` 漏判 `l == 0` 负下标 | 容器幽灵变量 `size(v)` + 关系不等式 |
| **Level 2** | 二分查找与峰值查找 | 循环内 `a[mid + 1]` 安全证明 vs 退出后漏判 `l < n` 直接访问 `a[l]` | 阈值加宽 + 下降变窄 + 中点保序规则 |
| **Level 3** | 双指针、快排 Partition 与单调队列 | 反转循环和式 `l + r == n - 1`；单调队列 `head <= tail` 越界读写 | TVPI 和式/差式约束 + 变量分簇 |
| **Level 4** | 链式前向星存无向图 | 跨函数 `add_edge` 调两次使 `tot` 达 `2 * m`，边数组误开 `m + 1` | 纯关系过程间摘要 + TVPI 倍率约束 + 同余域 |
| **Level 5** | Dinic 最大流反向边与 ZKW 线段树 | 偶数容量 `2 * m` 下 `e ^ 1` 安全证明；起始边号错设 `1` 且奇容量越界 | TVPI + 同余域（`mod 2`）归约积 + 位异或规则 |
| **Level 6** | 0-1 背包、滚动数组与区间 DP | 背包 `dp[j - w]` 负下标；滚动数组 `(i - 1) % 2 == -1`；区间 DP `l + len <= n` | 向零截断取模语义 + 三变量公共子表达式提升 |
| **Level 7** | 二叉堆 `sift_down` 与树状数组（BIT） | 堆 `rc = 2 * u + 1` 漏判 `rc <= sz`；BIT 误开 `bit(n)` 与 `x == 0` 入口风险 | TVPI 系数 2 约束 + `lowbit` 规则 + 自顶向下前置传播 |
| **Level 8** | 递归归并排序与标志位查找 | 递归 `[l, mid]`/`[mid+1, r]` 归并越界；`bool found` 标志关联 `pos >= 0` | 递归 SCC 摘要收敛 + 自顶向下上下文 + 有界迹划分 |

### 4. 多层次测试与横向评测方法

为保证分析器的正确性与评测结论的客观性，项目将配套四层测试与对比流程：

1. **抽象域代数单元测试（GoogleTest）**：针对区间域、同余域、二维半平面凸多边形、TVPI 传递闭包、变量分簇、归约积和投影消除编写 120+ 条单元测试，验证格公理（交换律、单调性）、半平面规约与整数格点收紧的正确性、安全上近似性质以及加宽算子的收敛性。
2. **注释驱动的基础语义回归测试集**：在 `tests/cases/` 下构建 50+ 个 C++ 测试文件，逐行使用 `// EXPECT: PROVED_SAFE`、`// EXPECT: PROVED_OOB` 与 `// EXPECT: REDUNDANT_CHECK` 声明预期结果，由自动化脚本比对校验。
3. **域精度与性能消融实验**：在基础测试集与 Level 1–8 竞赛基准上，分别运行 `--domain=interval`、`--domain=octagon`、`--domain=tvpi`、`--domain=product` 以及关闭/开启过程间摘要的配置，统计安全证明率、冗余检查检出率、缺陷召回率与运行耗时，用实测数据量化每一层抽象域（尤其从八角形升级到 TVPI + 同余归约积）带来的收益。
4. **开源工具实测对比与动态复现**：在统一的 Docker 容器中，对同一批 Level 1–8 算法竞赛代码及若干开源 C++ 轻量算法/容器代码分别运行 Clang `-Warray-bounds`、Clang Static Analyzer、Cppcheck、IKOS（如环境兼容）与 `RelBounds`，如实记录各工具的检出数、误报数、证明率与耗时，并通过 AddressSanitizer 构造输入对 `RelBounds` 报出的越界缺陷做真实运行时复现核验。
