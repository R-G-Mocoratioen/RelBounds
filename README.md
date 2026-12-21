# RelBounds：面向现代 C++ 的关系型抽象解释越界与冗余检查审计器

![RelBounds 与主流静态分析工具的实测对比](docs/hero_comparison.png)

## 一、从主流工具集体漏报的两个案例说起

下面这段代码只有 10 行（收录于 [qoj_4.cpp](tests/cp_benchmarks/qoj_4.cpp)），先读入长度 `n`，再创建长度为 `n` 的 `std::vector<int>`，随后把循环条件误写成了 `i <= n`：

```cpp
#include <bits/stdc++.h>
using namespace std;
signed main() {
  int n;
  cin >> n;
  vector<int> v(n);
  for (int i = 0; i <= n; i++) {
    cin >> v[i];
  }
}
```

只要程序运行，循环就一定会执行到 `i == n` 这一轮，此时 `v[n]` 必然越界写入。但在 Ubuntu 26.04 容器环境中，我们对这段代码运行 Clang 21 的 `-Warray-bounds`、Clang Static Analyzer（开启 `core,security.ArrayBound`）与 Cppcheck 2.19（开启 `--enable=all`），三者都输出了 **0 条告警**。面对真实开源项目 FastNetMon 的高危堆越界漏洞 CVE-2026-48689（收录于 [real_world_bugs.cpp](tests/cp_benchmarks/real_world_bugs.cpp)）时，这三款工具同样集体漏报：

```cpp
bool fastnetmon_append_buggy(int max_size, int shift, int len, const std::vector<uint8_t>& src) {
    if (max_size <= 0 || shift < 0 || len <= 0) return false;
    if ((int)src.size() < len) return false;
    std::vector<uint8_t> storage(max_size, 0);

    // CVE-2026-48689：右侧多写了 + 1，放行了 shift + len == max_size + 1
    if (shift + len > max_size + 1) {
        return false;
    }
    int last = shift + len - 1;
    storage[last] = src[len - 1]; // last 可达 max_size，越界写入 1 字节
    return true;
}
```

在这两段代码上，`RelBounds` 都能直接给出精确诊断。在 `qoj_4.cpp` 中，工具会先根据 `vector<int> v(n)` 建立 `size(v) == n >= 0`，再推导出循环末轮必达状态 `-size(v) + i == 0`，把 `v[i]` 直接定性为必然越界（`PROVED_OOB`）。在 FastNetMon 的漏洞函数里，引擎导出 `-size(storage) + last <= 0`，报出 `storage[last]` 存在潜在越界（`POTENTIAL_OOB`）。一旦按官方补丁去掉右侧的 `+ 1`，上界就会收紧为 `-size(storage) + last <= -1`，引擎随之将 `storage.at(last)` 证明为必然安全（`PROVED_SAFE`），并标出 `.at()` 的运行时边界检查已经冗余（`REDUNDANT_CHECK`）。

面对现代 C++ 容器与多变量下标时，主流分析与检测工具往往会遇到以下四类瓶颈：

- **编译器内置告警（如 GCC 与 Clang 的 `-Warray-bounds`）**：这类检查主要针对编译期长度已知的原生数组和常量下标。一旦数组换成运行时确定长度的 `std::vector`，或者下标来自循环变量与输入参数，编译器在编译期就会失去判定依据。
- **动态检测与标准库硬化模式（如 AddressSanitizer、UBSan、`-D_GLIBCXX_ASSERTIONS`）**：动态插桩只有在测试用例实际执行到出错路径时才会报错，未覆盖分支里的越界缺陷会直接漏掉。此外，如果在热循环里长期保留运行时边界检查，程序的执行速度就会明显下降。
- **Clang Static Analyzer 与 Cppcheck**：Clang Static Analyzer 基于路径敏感的符号执行，对循环通常只展开有限步数，因此难以归纳出对任意长度 `n` 都成立的循环不变量，对 `std::vector` 内部的动态堆分配与三指针结构也缺少完整建模。Cppcheck 侧重语法模式匹配和轻量值流分析，一旦安全条件依赖多个运行时变量的联合不等式（例如 `shift + len <= max_size`、反向遍历 `j = n - 1 - i` 或跨函数累加的边计数器 `tot <= 2 * m - 1`），它就会漏报或误报。
- **基于 LLVM IR 的开源抽象解释器（如 NASA IKOS 与 SeaHorn/Clam）**：这类工具虽然已经实现了区间、差分约束与八角形等关系型抽象域，但它们工作在编译后的 LLVM IR 层面，分析 `std::vector<T>` 等 C++ 模板容器时会遭遇三类底层障碍。首先，容器的 `size()` 会被编译为 `ptrtoint` 指针转整数指令以及按元素字节数 `sizeof(T)` 做的算术右移，内存抽象域遇到 `ptrtoint` 时往往只能保守放宽为无界；即便还原出同基址的字节偏移差，只允许 $\pm 1$ 系数的八角形域也无法直接表达 $\text{offset}(\text{finish}) - \text{offset}(\text{start}) = 4 \cdot \text{size}$ 这种带系数线性关系。其次，`push_back` 展开后的扩容函数 `_M_realloc_insert` 包含重新分配堆块与拷贝释放，按分配点区分内存对象的堆抽象容易把多次扩容合并并触发弱更新，冲掉容器长度与缓冲区字节数之间的联系。最后，标准库模板展开会引入大量 `invoke` 与 `landingpad` 异常控制流，显著扩大变量规模并拖慢关系域收敛。

针对上述障碍，`RelBounds` 直接构建在 Clang 抽象语法树（AST）与控制流图（CFG）层面，绕过标准库模板的底层展开，将原生数组、动态堆数组、指针算术以及常见 STL 容器和视图统一映射到纯 C++20 自实现的关系型抽象解释引擎中。在一次扫描中，工具同时完成两项审计任务：

1. **静态越界审计**：检查所有数组下标、容器访问（`operator[]`、`.at()`、`.front()`、`.back()`）与指针偏移是否满足 $0 \le \text{index} < \text{length}$，将每个访问点归类为必然安全（`PROVED_SAFE`）、必然越界（`PROVED_OOB`）、潜在越界（`POTENTIAL_OOB`）或无法证明（`UNPROVEN`），并输出该程序点收敛后的数学不变量。
2. **冗余边界检查审计**：检查 `.at()` 调用以及显式编写的 `if (i < v.size())` 防御条件，找出在所有可达执行下都不会触发越界处理的检查点，标记为 `REDUNDANT_CHECK`，帮助开发者在消除多余运行时检查时有据可依。

---

## 二、核心技术与实现细节

`RelBounds` 全程在纯数值抽象域内部完成不动点求解与安全蕴含判定，不依赖外部 SAT 或 SMT 求解器。整条分析流水线分为四层：Clang 前端将 C++ 源码翻译为保留容器语义的内部数值中间表示 `RelIR`；多层次关系型抽象域提供精确的数值运算与格操作；过程内与过程间不动点引擎完成循环归纳与跨函数摘要传递；审计与报告模块依据收敛后的抽象状态输出诊断、JSON/SARIF 报告与带不变量标注的 CFG 图。

作者本人进行了抽象层面的算法设计、规定了文档的行文结构，代码实现和文档撰写由 Codex + ChatGPT 6.3 Astra 完成。

### 1. 与《软件分析技术》课程内容的对应关系

`RelBounds` 的核心算法直接落地并扩展了课程中的多套基础理论：

| 课程主题                       | 对应模块与实现内容                                                                                                        | 在工具中的实际作用                                                                          |
| ------------------------------ | ------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------- |
| **数据流分析与格上不动点迭代** | `FixpointEngine`（基于工作表的混沌迭代、区间域、延迟加宽、阈值加宽、下降变窄）                                            | 在含任意循环次数的函数控制流图上保证分析停机，并自动收敛出循环不变量                        |
| **关系型抽象域与归约积**       | `IntervalDomain`、`OctagonDBM`（基线）、`PlanarPoly`、`TvpiDomain`、`PackedTvpi`、`CongruenceDomain`、`ReducedProduct`    | 突破单变量区间与 $\pm 1$ 系数八角形域的限制，捕捉带整数系数的双变量线性不等式及奇偶同余关系 |
| **过程间分析与函数摘要**       | `CallGraphBuilder`（Tarjan 强连通分量分解）、`SummaryManager`（自底向上关系摘要）、`TopDownRefiner`（自顶向下上下文下推） | 在跨函数调用与递归函数间精确传递返回值范围、引用参数增量及容器长度前置条件                  |
| **有界路径敏感扩展**           | `FixpointEngine` 中的布尔标志有界迹划分（Bounded Trace Partitioning）                                                     | 在控制流汇合处按局部布尔标志值分桶保存状态，防止标志位与合法下标之间的关联丢失              |

### 2. 绕过 STL 模板展开的 AST/CFG 幽灵变量建模

如果把 `<vector>` 展开成底层指针和堆分配代码，分析器很快就会陷入模板细节。因此，在将 Clang AST 与 Clang CFG 翻译为 `RelIR` 时，`RelBounds` 会为每个数组、堆缓冲区、容器和视图自动绑定一组**幽灵变量**（源码里并不显式声明、由分析器维护的逻辑整数变量），用来追踪内存对象的长度与偏移：

- 对原生数组 `T a[N]` 与 `std::array<T, N>`，前端直接绑定常量长度 `len(a) == N`。
- 对 `new T[n]` 或 `malloc(n * sizeof(T))` 分配的指针 `p`，前端维护分配长度 `alloc(p) == n` 与当前偏移 `offset(p) == 0`。执行指针算术 `q = p + k` 时，前端自动注入 `alloc(q) == alloc(p)` 与 `offset(q) == offset(p) + k`。
- 对 `std::vector` 与 `std::string`，前端同时维护元素个数 `size(v)` 与已分配容量 `cap(v)`，并保持不变式 $0 \le \text{size}(v) \le \text{cap}(v)$；对二维嵌套容器（如 `std::vector<std::vector<int>>`），前端会进一步记录内层容器的尺寸维度。
- 对 `std::span` 与 `std::string_view`，前端维护视图长度 `len(s)`。通过 `std::span s(v)` 构造视图时，前端直接注入 `len(s) == size(v)`；调用 `s.subspan(off, cnt)` 时，前端注入 `len(sub) == cnt` 并生成对应的边界检查义务。
- 对 `main(int argc, char** argv)`，前端自动绑定 `alloc(argv) == argc` 与 `argc >= 1`。

借助幽灵变量，常见容器成员函数会被直接翻译为精确的数值转移：调用 `v.push_back(x)` 会令 `size(v)` 加 1，调用 `v.resize(n)` 会将 `size(v)` 设为 `n`，调用 `v.clear()` 会将 `size(v)` 归零。特别是调用 `v.reserve(n)` 时，分析器只会施加 `cap(v) >= n` 的约束，不会改动 `size(v)`。因此当程序在 `v.reserve(n)` 之后立刻写 `v[i] = 0` 时，分析器看到的仍是 `size(v) == 0`，能把这类常见的误用直接判定为必然越界（`PROVED_OOB`）。

此外，前端在翻译 CFG 时实现了三项实用的轻量提升技巧：

1. **短路逻辑条件提取**：把 `if` 与循环守卫里的 `&&`、`||` 拆解为精确的分支约束，使所有守卫不等式都能沿对应控制流边完整送入抽象域。
2. **三变量公共线性子表达式提升**：双变量线性域一次只能直接关联两个变量。遇到 FastNetMon 漏洞中的 `shift + len > max_size + 1` 或区间动态规划里的 `l + len <= n` 时，前端会自动把反复出现的线性组合 `shift + len` 或 `l + len` 提取为辅助维度，使双变量关系域可以顺利衔接三变量约束。
3. **只读小常量数组区间提取**：遇到网格搜索的方向偏移表 `const int dx[4] = {-1, 1, 0, 0}` 时，前端会记录数组元素的取值范围 `[-1, 1]`，以便后续推导 `nx = x + dx[d]` 的边界变化。

### 3. 128 位精确二维凸多边形、变量分簇 TVPI 与归约积

`RelBounds` 自实现了一套组合式数值抽象域，由**区间域**、**Granger 动态模数同余域**与**变量分簇 TVPI 域**通过**归约积（Reduced Product）**协同工作，从而在保持分析速度的同时证明带倍率缩放和位运算的下标。项目也实现了八角形差分约束矩阵（`OctagonDBM`），作为消融实验的对照基线。

- **双变量线性不等式域（TVPI）与精确 128 位二维凸多边形**：八角形域只支持 $\pm x \pm y \le c$ 这类单位系数不等式，遇到无向图边数组 `2 * m`、二叉堆下标 `2 * u + 1` 或 ZKW 线段树 `2 * M` 时，系数大于 1 的线性关系就会丢失。TVPI 域（Two Variables Per Inequality）将不等式推广为带任意整数系数的 $ax + by \le c$（$a, b, c \in \mathbb{Z}$）。在底层实现中，`PlanarPoly` 为每对变量 $(x, y)$ 维护一个按逆时针极角有序排列的二维半平面凸多边形，并全程采用 128 位有符号整数 `__int128` 精确计算叉积、直线交点、有界或无界凸包合并以及整数格点收紧（例如将 $2x \le 5$ 收紧为 $x \le 2$），彻底避免了浮点舍入误差。对三元组 $(x, y, z)$ 执行平面传递闭包时，引擎通过双变量 Fourier-Motzkin 消元消去公共变量 $y$，推导出 $(x, z)$ 之间的隐含线性不等式，并限制派生不等式系数与单平面边数以防规模膨胀。
- **动态变量分簇（Variable Packing）**：如果把函数里所有变量放进同一张 TVPI 投影表，传递闭包的计算量会随变量数急剧增长。`PackedTvpi` 按照赋值与分支条件中的变量共现关系，将整函数变量动态划分为若干互不耦合的小簇，每簇通常只含几个到十几个变量并各自维护独立的投影表；只有当某条语句同时引用两个不同簇里的变量时，引擎才将对应的两个小簇合并。这样一来，工具在较大函数上也能保持快速的闭包计算。
- **Granger 动态模数同余域（Congruence）**：同余域为每个变量维护非负模数与余数对 $(m, r)$，表示集合 $m\mathbb{Z} + r$，其中 $m = 0$ 表示精确常量 $\{r\}$，$m = 1$ 表示全整数集 $\mathbb{Z}$，$m > 1$ 表示同余类 $x \equiv r \pmod m$。模数 $m$ 可以是 64 位整数范围内的任意值，不局限于固定小常数。合并（Join）通过求最大公约数 $\gcd(m_1, m_2, |r_1 - r_2|)$ 完成，求交（Meet）通过扩展欧几里得算法与中国剩余定理求解（无解时返回底元 $\bot$）。每次合并都会令模数变为更小的正因子，任意上升链的长度至多为 $O(\log m)$，因此同余域天然满足有限上升链条件，不需要加宽就能保证终止。
- **归约积协同收紧与位运算/取模转移规则**：每次状态更新后，`ReducedProduct::reduce()` 会让区间域、同余域与分簇 TVPI 域相互交换边界信息来收紧彼此。例如 TVPI 推出 $x \le 2n$ 且同余域知道 $x \equiv 1 \pmod 2$、$2n \equiv 0 \pmod 2$ 时，归约算子会把整数上界直接收紧为 $x \le 2n - 1$。在此基础上，归约层针对 C++ 算法代码中高频出现的位运算与取模实现了四条专门的精确转移规则：
  1. **偶数上界下的按位异或 `^ 1` 封闭性**：当区间域与 TVPI 推出 $0 \le e \le U - 1$ 且同余域证明上界 $U \equiv 0 \pmod 2$ 时，按位异或 1 只会在相邻的偶数与奇数 $(2k, 2k+1)$ 之间互换，绝不会跳出区间 $[0, U - 1]$。归约算子据此直接注入 $0 \le (e \oplus 1) \le U - 1$，在纯数值抽象域内严格证明 Dinic 最大流反向边 `cap.at(e ^ 1)` 与非递归线段树兄弟节点 `tree.at(p ^ 1)` 的安全性。只有上界为偶数时该封闭性才成立，所以容量为奇数 `2 * m + 1` 时这条规则不会触发，工具也就能够准确报出 `e == 2 * m` 时 `e ^ 1 == 2 * m + 1` 的越界风险。
  2. **中点移位 `(l + r) >> 1` 保序规则**：当 $l \le r - 1$ 时，直接推出 $l \le \text{mid} \le r - 1$，避免二分查找中因为整型除法放宽而丢掉 `mid < r` 或 `mid + 1 <= r` 的上界关系。
  3. **树状数组低位运算 `x & -x` 规则**：当 $x \ge 1$ 时，直接推出 $1 \le (x \mathbin{\&} -x) \le x$，从而在树状数组迭代更新中保持下标正性与单调推进。
  4. **C++ 向零截断取模（`%`）**：C++ 的向零截断取模在被除数为负时会返回负余数，不同于恒为非负的数学取模。区间域依据被除数的符号保留负余数范围，因此当滚动数组写出 `prev = (i - 1) % 2` 时，`i == 0` 处会精确得到 `prev == -1`，直接暴露负下标越界。

### 4. 过程内不动点、有界迹划分与首末轮必达分析

在单个函数的 `RelIR` 控制流图上，`FixpointEngine` 采用基于工作表的混沌迭代求解每个程序点的抽象状态。区间域与 TVPI 域的格高度无限，循环体若一直做精确合并可能无法停机，因此求解器在循环头组合使用了三项标准收敛技术：

1. **延迟加宽（Delayed Widening）**：循环头在前 $k$ 次（默认 $k = 2$）访问时只执行精确合并，让固定步数很少的循环直接稳定下来；超过 $k$ 次后才启用加宽算子。
2. **自动阈值加宽（Widening with Thresholds）**：迭代开始前，前端自动扫描函数内所有分支条件与容器尺寸，收集候选阈值集合。执行加宽时，放宽的边界优先吸附到阈值集合里大于当前值的最小候选值，防止边界一步退化为正负无穷。
3. **下降变窄（Narrowing）**：加宽收敛得到安全上近似之后，求解器会沿控制流执行固定轮数（默认 2 轮，大图自动降为 1 轮以控制开销）的变窄迭代，利用循环退出条件把过度放宽的区间与平面约束往回拉紧。

在标准不动点框架之上，`FixpointEngine` 额外实现了两项大幅提升实际检出率与证明率的关键技巧：

- **布尔标志有界迹划分（Bounded Trace Partitioning）**：C++ 代码经常先用布尔标志记录某个查找是否成功（例如 `bool found = false; int pos = -1; ... if (found) return a.at(pos);`）。如果在汇合点直接把两条路径合并，`found` 会放宽为 `[0, 1]`，`pos` 会放宽为 `[-1, n - 1]`，后续遇到 `if (found)` 分支时，分析器已经无法找回 `pos >= 0` 这一约束。为此，`FixpointEngine` 会自动选取函数内最多 `traceDepth` 个（默认 2 个）局部布尔变量，按它们的常量真假取值编码为分桶键，在控制流传播过程中分开维护多份抽象状态。这样在 `found == true` 的桶里，`0 <= pos < size(a)` 的约束就能完整保留到 `a.at(pos)` 处。
- **首轮与末轮必达迭代分析（离散介值定理）**：普通的抽象解释给出的是所有循环迭代的并集上近似，因此面对 `for (int i = 0; i <= n; i++) cin >> v[i];`（`qoj_4.cpp`）或 `prev = (i - 1) % 2`（滚动数组）时，合并后的状态只知道 `0 <= i <= n` 或 `-1 <= prev <= 1`，通常只能报出潜在越界，无法断定必然越界。在不动点收敛后，`FixpointEngine` 会追加一轮可靠的必达路径检查，用来把必然触发的越界从潜在告警中区分出来：
  1. **首轮必达分析**：求解器从循环头的所有非回边前驱汇总收敛后的循环前状态，沿循环体入口的真分支出发，**仅在后继块唯一可行（无分支不确定性）**的确定路径上顺序传播。如果某检查点在这条首轮必达路径上已经必然越界（例如滚动数组在 `i == 0` 处 `prev == -1`，或单调队列漏写 `<` 导致首轮 `tail - 1 == -1`），系统会将其直接定性为 `PROVED_OOB`。
  2. **单位步长末轮必达分析**：如果这条确定路径恰好完整走回循环头回边，求解器会继续检查三个条件：循环守卫可规范化为 `iv <= U`（或 `iv >= L`）且边界 `U`（或 `L`）在循环体内保持不变，循环体对归纳变量 `iv` 执行精确的 `+1`（或 `-1`）更新，且循环前状态严格蕴含循环必然进入（例如 `qoj_4.cpp` 中 `vector<int> v(n)` 保证 `size(v) == n >= 0`，所以进入循环前 `i == 0 <= n` 恒成立）。三个条件同时满足时，按离散介值定理，循环必然执行 `iv == U`（或 `iv == L`）的最后一轮。引擎将边界等式 `iv == U` 注入收敛后的循环头状态并沿确定路径重演，就能直接把 `qoj_4.cpp` 的 `v[n]` 与 0-1 背包错误版 `for (int j = W; j >= 0; --j)` 中的 `dp[j - w]` 定性为 `PROVED_OOB`。

### 5. 纯关系过程间函数摘要与自顶向下上下文下推

如果把跨函数调用一概保守放宽，像链式前向星加边 `add_edge(u, v, tot, ...)` 或 `recvfrom_model` 这类辅助函数就会切断变量关系，导致漏报和大量误报。`RelBounds` 在纯数值抽象域内部实现了两阶段过程间分析，不需要外部求解器，也不需要人工写函数注解：

- **阶段一：自底向上构造关系摘要（`SummaryManager`）**。`CallGraphBuilder` 先提取翻译单元内的调用图，并用 Tarjan 算法划分为强连通分量（SCC），按被调函数优先的逆拓扑序逐个求解。分析函数 `f` 时，系统先扫描出函数实际修改过的参数与容器长度，只为涉及的参数和容器长度建立只读的入口副本变量（如 `tot_in`、`max_len_in`、`size_in(to)`），在函数入口施加等式 `tot == tot_in`、`size(to) == size_in(to)`。函数体不动点收敛后，系统对出口状态执行 TVPI 平面传递闭包，再通过变量消元投影掉所有局部变量，仅保留入口副本、修改后的出口参数、返回值与容器长度之间的 TVPI 约束、同余约束，以及从函数内部检查点提取出的参数前置条件（`req: 0 <= tot < size(to)`）。例如，该投影过程可以为链式前向星加边函数 `add_edge` 导出 `tot_out - tot_in == 1`，也可以为网络接收封装 `recvfrom_model(max_len, incoming_len)` 导出返回值约束 `ret >= -1` 与 `ret <= max_len_in`。遇到递归 SCC 时，引擎在摘要空间上执行迭代加宽直至摘要稳定。
- **阶段二：调用点实例化与自顶向下上下文传播（`TopDownRefiner`）**。在主调函数遇到调用 `y = f(a)` 时，分析器把 `f` 的摘要变量重命名为临时变量，将实参与入口副本绑定，与当前状态求交并做闭包，最后投影掉临时变量，从而把被调函数的返回值范围与引用参数增量带回主调函数。全部摘要生成后，`TopDownRefiner` 再按调用图自顶向下的拓扑序遍历一遍，把所有调用点传入的实参状态投影到被调函数形参上并合并，作为被调函数的新入口上下文重新运行不动点（递归 SCC 上做最多 3 轮带加宽的入口上下文迭代）。经过这一轮下推，像递归归并排序 `merge_sort_rec(a, tmp, l, r)` 或内部辅助函数 `add_edge` 就能自动继承主调方保证的 `0 <= l <= r < size(a)` 与 `1 <= u <= n < size(head)`，大幅消除内部误报；同时，所有调用点前置条件告警统一在最终收敛的调用点状态上校验，避免中间未收敛状态产生虚假告警。

### 6. 越界与冗余检查双重审计规则

在最终收敛的抽象状态 $S$ 上，`BoundsAuditor` 通过纯抽象域蕴含查询完成越界与冗余检查两项判定。

对于每次内存访问，审计器将安全条件记为 $P_{\text{safe}} \equiv (\text{idx} \ge 0) \land (\text{idx} - \text{len} \le -1)$，并按如下规则将其划归四类结论之一：

- **`PROVED_OOB`（必然越界）**：首轮或末轮必达状态与 $P_{\text{safe}}$ 求交为 $\bot$，或者某个可达迹分桶与 $P_{\text{safe}}$ 求交为 $\bot$。
- **`PROVED_SAFE`（必然安全）**：所有可达分桶都直接蕴含 $P_{\text{safe}}$，或分别与 $\text{idx} < 0$ 及 $\text{idx} \ge \text{len}$ 求交皆为 $\bot$。
- **`POTENTIAL_OOB`（潜在越界）**：既不满足必然安全也不满足必然越界，但存在分桶明确推导出 $\text{idx}$ 下界小于 0 或 $\text{idx} - \text{len}$ 上界达到非负值。
- **`UNPROVEN`（无法证明）**：上下界发散，抽象状态既无法推出安全条件，也找不到明确的越界边界证据。

对于 `.at()` 调用以及前端识别出的显式边界守卫（如 `if (idx < v.size())`），如果所有可达分桶均满足 $P_{\text{safe}}$（即越界分支 $\text{idx} < 0$ 与 $\text{idx} \ge \text{len}$ 求交皆为空集），就说明该检查在所有可达执行下恒不触发越界处理。审计器会将其标记为 **`REDUNDANT_CHECK`**，并给出可安全替换为 `operator[]` 的提示。

---

## 三、一键复现与命令行参数说明

项目根目录提供了基于 `ubuntu:26.04` 的 [Dockerfile](Dockerfile)，已预装 LLVM/Clang 21.1.8、CMake 4.2、Ninja、lld、GoogleTest、nlohmann/json、Cppcheck 2.19 与 Graphviz。按下面五个步骤逐条复制执行，即可在几分钟内从零编译并直观看到 `RelBounds` 的全部效果。

### 1. Docker 镜像构建

在宿主机终端切换到 `project/` 目录后，应先运行下面这条命令构建开发镜像（首次构建会拉取基础镜像并安装依赖，大约耗时 2 至 5 分钟）：

```bash
docker build -t relbounds-dev .
```

### 2. 交互式开发容器启动

镜像构建完成后，可以按宿主机系统选择下面对应的命令启动容器并进入交互式 Bash。命令会把当前 `project/` 目录挂载为容器内的 `/workspace`，并创建一个名为 `relbounds-build` 的持久化卷挂载到 `/build`（将编译产物保存在容器卷里，可以避开 Windows/macOS 跨盘 IO 瓶颈，让编译和运行快几倍）。

**Linux / macOS / WSL2（Bash / Zsh）：**

```bash
docker run -it --rm -v "$PWD:/workspace" -v relbounds-build:/build relbounds-dev
```

**Windows PowerShell：**

```powershell
docker run -it --rm -v "${PWD}:/workspace" -v relbounds-build:/build relbounds-dev
```

执行成功后，终端提示符会切换为 `root@<container-id>:/workspace#`。**接下来第 3 节与第 4 节中的所有命令都须在这个容器终端里逐条复制运行。**

### 3. 容器内编译与单元测试

进入容器的 `/workspace` 目录后，可以依次执行下面的配置、编译与单元测试命令：

```bash
cmake -S /workspace -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build /build -j$(nproc)
ctest --test-dir /build --output-on-failure
```

编译与测试通过后，终端会输出 `100% tests passed, 0 tests failed out of 14`，生成的命令行可执行文件位于 `/build/relbounds`。

### 4. 核心案例体验与完整复现

#### 体验一：`qoj_4.cpp` 极简循环越界对比

在容器终端中可以先依次运行三大主流静态分析工具，确认三者均无越界告警，再运行 `RelBounds` 查看直接输出的 `PROVED_OOB` 诊断与末轮不变量 `-size(v) + i == 0`：

```bash
# 先依次运行三大主流静态分析工具，三者均无越界告警
clang++ -std=c++20 -O2 -Wall -Wextra -Warray-bounds -fsyntax-only tests/cp_benchmarks/qoj_4.cpp
clang++ --analyze -std=c++20 -Xanalyzer -analyzer-checker=core,security.ArrayBound -o /tmp/csa.plist tests/cp_benchmarks/qoj_4.cpp
cppcheck --enable=all --std=c++20 --suppress=missingIncludeSystem --quiet tests/cp_benchmarks/qoj_4.cpp

# 再运行 RelBounds，直接输出 PROVED_OOB 与末轮不变量 -size(v) + i == 0
/build/relbounds tests/cp_benchmarks/qoj_4.cpp --interproc --audit-redundant -- -std=c++20
```

#### 体验二：5 个真实开源越界缺陷与官方补丁校验

运行下面这条命令，即可一次检验 [real_world_bugs.cpp](tests/cp_benchmarks/real_world_bugs.cpp) 中收录的 FastNetMon（CVE-2026-48689）等 5 个真实开源越界漏洞与官方修复补丁：

```bash
/build/relbounds tests/cp_benchmarks/real_world_bugs.cpp --interproc --audit-redundant --dump-summaries -- -std=c++20
```

终端会同时打印跨函数摘要（如 `recvfrom_model` 的 `-max_len_in + ret <= 0`）、全部 5 个漏洞版本的精准告警，以及全部官方修复版本的 `PROVED_SAFE` 与 `REDUNDANT_CHECK` 证明。

#### 体验三：综合算法 Demo 与 CFG 矢量图导出

通过下面两组命令，可以在终端查看链式前向星跨函数摘要、Dinic `e ^ 1` 证明、二分越界与滚动数组负下标，并把带程序点不变量标注的 CFG 导出为 `demo.svg`（渲染结果会直接出现在宿主机 `project/demo.svg`）：

```bash
# 终端查看四个典型竞赛场景的诊断与函数摘要
/build/relbounds tests/cp_benchmarks/cp_demo.cpp --interproc --audit-redundant --dump-summaries -- -std=c++20

# 导出带程序点不变量的 Graphviz 图并渲染为 SVG
/build/relbounds tests/cp_benchmarks/cp_demo.cpp --domain=product --dump-dot=demo.dot -- -std=c++20
dot -Tsvg demo.dot -o demo.svg
```

#### 体验四：Level 1–8 消融实验与横向评测复现

运行自动化脚本，即可一键复现 Level 1–8 基准上的详细审计结果、五组消融配置以及与三大开源工具的横向对比表：

```bash
python3 tests/run_benchmarks.py --mode=all
```

#### 体验五：接入任意 CMake 工程与 SARIF 报告导出

如果要在真实多文件 C++ 工程上运行 `RelBounds`，应先让目标工程通过 CMake 生成 `compile_commands.json`（开启 `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`），再通过 `-p` 参数指定该目录：

```bash
/build/relbounds -p /path/to/target_project/build /path/to/target_project/src/*.cpp \
  --interproc --format=sarif -o report.sarif
```

验证完毕后，输入 `exit` 即可退出并自动清理容器（编译缓存保留在 `relbounds-build` 卷中，下次进入容器不必重新编译）。

### 5. 命令行参数参考

`relbounds` 的基本调用格式为 `relbounds [选项] <源文件...> [-- <额外 Clang 编译参数>]`，支持以下全部选项：

| 参数                                         | 默认值              | 功能说明                                                                                                                        |
| -------------------------------------------- | ------------------- | ------------------------------------------------------------------------------------------------------------------------------- |
| `-p <dir-or-file>`                           | 无                  | 指定包含 `compile_commands.json` 的构建目录或其文件路径，用于多文件 CMake 工程分析                                              |
| `--domain=<kind>`                            | `product`           | 切换底层抽象域，支持 `interval`（区间）、`octagon`（八角形）、`tvpi`（分簇 TVPI）与 `product`（区间 + 同余 + 分簇 TVPI 归约积） |
| `--interproc` / `--no-interproc`             | `--interproc`       | 开启或关闭纯关系过程间函数摘要与自顶向下上下文传播                                                                              |
| `--audit-redundant` / `--no-audit-redundant` | `--audit-redundant` | 开启或关闭 `.at()` 调用及显式 `if (i < v.size())` 边界判断的冗余审计                                                            |
| `--trace-depth=<N>`                          | `2`                 | 设定有界迹划分追踪的局部布尔标志变量上限；设为 `0` 时关闭迹划分                                                                 |
| `--format=<fmt>`                             | `text`              | 指定输出格式，支持 `text`（终端诊断）、`json`（结构化数据）与 `sarif`（SARIF 2.1.0 标准报告）                                   |
| `-o <file>`                                  | 标准输出            | 将分析报告写入指定文件（写入文件时自动关闭 ANSI 颜色转义）                                                                      |
| `--only-warnings`                            | 关闭                | 仅在文本输出中显示告警和错误，隐藏 `PROVED_SAFE` 访问点                                                                         |
| `--no-color`                                 | 关闭                | 禁用文本输出中的 ANSI 终端颜色                                                                                                  |
| `--dump-summaries`                           | 关闭                | 在文本报告开头打印所有函数推导出的过程间关系摘要                                                                                |
| `--dump-invariants`                          | 关闭                | 向标准错误输出每个函数各个基本块入口收敛后的完整不变量                                                                          |
| `--dump-ir`                                  | 关闭                | 向标准错误输出所有函数经 Clang 前端翻译后的内部数值表示 `RelIR`                                                                 |
| `--dump-dot=<file>`                          | 无                  | 将带收敛不变量标注的程序控制流图导出为 Graphviz `.dot` 文件                                                                     |
| `-- <clang-flags>`                           | `-std=c++20`        | 将 `--` 之后的参数原样传递给 Clang 前端（例如 `-std=c++20 -Iinclude -DDEBUG`）                                                  |

---

## 四、评测结果与分析

以下全部数据均在 `relbounds-dev` 容器环境（Ubuntu 26.04，Clang 21.1.8，Cppcheck 2.19.0）中实际运行测得。

### 1. 单元测试与真实开源缺陷实测

核心引擎配套 14 组 GoogleTest 单元测试，覆盖向零截断取模、阈值加宽与变窄、任意模数同余与中国剩余定理求交、128 位精确二维凸包合并与整数格点收紧、TVPI 倍率推理与中点保序、归约积偶数上界异或封闭性与奇数容量反例、变量分簇、八角形对比基线、循环归纳、布尔迹划分以及过程间关系摘要。实测结果显示，全部 14 项测试均已通过，总耗时 0.11 秒。

在真实世界缺陷方面，[real_world_bugs.cpp](tests/cp_benchmarks/real_world_bugs.cpp) 收录了 5 个公开可查的开源 C++ 越界缺陷及其官方修复补丁，加上 10 行极简 STL 循环越界案例 [qoj_4.cpp](tests/cp_benchmarks/qoj_4.cpp)，四大工具在同一容器下的横向实测结果如下：

| 缺陷案例           | 缺陷类型与来源                                                                   | Clang `-Warray-bounds` | Clang Static Analyzer | Cppcheck 2.19 |                                       `RelBounds` 实测结果                                       |
| ------------------ | -------------------------------------------------------------------------------- | :--------------------: | :-------------------: | :-----------: | :----------------------------------------------------------------------------------------------: |
| **qoj_4.cpp**      | `vector<int> v(n)` 配合 `i <= n` 末轮必达越界写                                  |         未检出         |        未检出         |    未检出     |                           **检出 `PROVED_OOB`**（`-size(v) + i == 0`）                           |
| **CVE-2026-48689** | `fastnetmon`：`shift + len > max_size + 1` 三变量堆越界写                        |         未检出         |        未检出         |    未检出     |  **检出 `POTENTIAL_OOB`**（`-size(storage) + last <= 0`），修复版 `PROVED_SAFE` + 冗余 `.at()`   |
| **CVE-2023-40296** | `async-sockets-cpp`：跨函数 `recvfrom` 返回 `BUFFER_SIZE` 后写 `tempBuffer[len]` |         未检出         |         检出          |    未检出     |         **检出 `POTENTIAL_OOB`**（摘要 `-max_len_in + ret <= 0`），修复版 `PROVED_SAFE`          |
| **CWE-125**        | `ros/geometry2`：`frame_id > frames_.size()` 成员容器越界读                      |         未检出         |        未检出         |     检出      | **检出 `POTENTIAL_OOB`**（`frame_id - size(frames_) <= 0`），修复版 `PROVED_SAFE` + 冗余 `.at()` |
| **CWE-193**        | `squirrel`：`n - start > MAX_FORMAT_LEN` 后写 `fmt[diff + 2]`                    |         未检出         |        未检出         |     检出      |       **检出 `POTENTIAL_OOB`**（`0 <= diff <= 20, len(fmt) == 22`），修复版 `PROVED_SAFE`        |
| **Issue #200**     | `linuxtrack`：`buffer.reserve(length)` 误代 `resize` 导致空容器下标写            |         未检出         |        未检出         |     检出      |        **检出 `PROVED_OOB`**（`size(buffer) == 0`），修复版 `PROVED_SAFE` + 冗余 `.at()`         |

这组对照清楚反映出不同分析技术的盲区：Clang `-Warray-bounds` 在 6 个案例中全部漏报；Clang Static Analyzer 在 5 个涉及 `std::vector` 或未知循环次数的案例上全部漏报，只命中了固定常量数组 `tempBuffer[1024]` 的 `CVE-2023-40296`；Cppcheck 面对跨函数返回值上界（`CVE-2023-40296`）、三变量线性耦合（`CVE-2026-48689`）以及运行时长度循环（`qoj_4.cpp`）时均会漏报，因为这类缺陷超出了语法模式与局部值流规则的覆盖范围。`RelBounds` 不仅命中全部 6 处真实缺陷，而且在 `real_world_bugs.cpp` 共 16 处访问点上实现 **0 误报、0 `UNPROVEN`**，同时将 4 处修复后的 `.at()` 检查全部证明为冗余（全文件耗时约 0.9 秒）。

### 2. 综合算法 Demo 实测

在 [cp_demo.cpp](tests/cp_benchmarks/cp_demo.cpp) 的四个典型竞赛场景上，`RelBounds` 在一次扫描中给出了如下结果（12 处访问点中 8 处 `PROVED_SAFE`、1 处 `PROVED_OOB`、1 处 `POTENTIAL_OOB`、2 处 `UNPROVEN`，另含 4 处跨函数调用点告警与 2 处冗余 `.at()` 证明）：

- **链式前向星无向图加边**：引擎自动推导出函数摘要 `add_edge -> { tot_out - tot_in == 1, req: 0 <= tot < size(to), 0 <= tot < size(nxt), 0 <= u < size(head) }`；经过自顶向下上下文下推后，`add_edge` 内部的 `head[u]` 被证明安全，主调函数循环内忘乘 2 导致的 `to` 与 `nxt` 容量不足也在调用点被精准告警。
- **Dinic 网络流反向边 `e ^ 1`**：归约积结合 `size(cap) == 2 * m` 与同余约束 `size(cap) == 0 (mod 2)`，直接把 `cap.at(e ^ 1)` 证明为 `PROVED_SAFE` 与 `REDUNDANT_CHECK`。
- **手写二分查找**：工具借助中点保序规则与下降变窄，证明循环内的 `a.at(mid)` 安全且检查冗余，同时在循环退出处精准指出 `a[l]` 满足 `-size(a) + l <= 0`，暴露出目标大于所有元素时 `l == n` 越界的经典缺陷。
- **滚动数组负数取模**：向零截断取模与首轮必达分析协作，精确算出 `i == 0` 时 `prev == -1`，将 `dp[prev]` 定性为 `PROVED_OOB`，并同步证明按位与写法 `dp[i & 1]` 与 `dp[(n - 1) & 1]` 必然安全。

### 3. Level 1–8 算法竞赛基准：消融实验与横向对比

项目在 `tests/cp_benchmarks/` 下构建了一套 8 级渐进式算法竞赛 C++ 基准套件，用来系统检验每一层抽象域与过程间分析的实际收益。套件中每个级别都成对包含错误版与安全版，共涉及 85 处访问点与 36 处 `.at()` 边界检查：

| 级别        | 基准文件                        | 考察的算法与典型缺陷                                                           | 起关键作用的机制                                 |
| ----------- | ------------------------------- | ------------------------------------------------------------------------------ | ------------------------------------------------ |
| **Level 1** | `level1_prefix_diff.cpp`        | 差分 `diff[r + 1]` 忘开 `n + 1`；前缀和 `pref[l - 1]` 漏判 `l == 0`            | 幽灵变量 `size(v)` + 关系不等式                  |
| **Level 2** | `level2_binary_search.cpp`      | 二分查找循环内 `a.at(mid)` / `a.at(mid + 1)` 安全证明与退出后漏判 `l < n`      | 阈值加宽 + 下降变窄 + 中点保序规则               |
| **Level 3** | `level3_two_pointers_monoq.cpp` | 反向双指针 `j = n - 1 - i`；单调队列 `head <= tail` 导致 `q[tail - 1]` 负下标  | TVPI 和差关系 + 首轮必达分析                     |
| **Level 4** | `level4_forward_star.cpp`       | 跨函数 `add_edge_fs` 调两次使 `tot` 达 `2 * m`，边数组误开 `m + 1`             | 纯关系过程间摘要 + TVPI 倍率约束                 |
| **Level 5** | `level5_dinic_zkw.cpp`          | 偶数容量 `2 * m` 下 `e ^ 1` 与 ZKW 线段树 `p ^ 1` 安全证明与奇数容量越界       | TVPI + 同余域（`mod 2`）归约积 + 位异或规则      |
| **Level 6** | `level6_dp_traps.cpp`           | 0-1 背包 `j >= 0` 负下标、滚动数组 `(i - 1) % 2 == -1`、区间 DP `l + len <= n` | 向零截断取模 + 末轮/首轮必达分析 + 三变量提升    |
| **Level 7** | `level7_heap_bit.cpp`           | 二叉堆 `rc = 2 * u + 1` 漏判 `rc <= sz`；树状数组误开 `bit(n)`                 | TVPI 系数 2 约束 + `lowbit` 规则                 |
| **Level 8** | `level8_mergesort_trace.cpp`    | 递归归并排序、`bool found` 标志关联 `pos`、`reserve()` 误用、网格方向数组      | 递归上下文下推 + 布尔有界迹划分 + 小常量数组区间 |

在全部 8 个基准文件上运行五组消融配置，实测数据如下：

| 配置                 | `PROVED_SAFE` | `PROVED_OOB` | `POTENTIAL_OOB` | `UNPROVEN` | 冗余 `.at()` 检出 | 跨函数调用点告警 | 总耗时 (ms) |
| -------------------- | ------------: | -----------: | --------------: | ---------: | ----------------: | ---------------: | ----------: |
| `Interval`（过程内） |             7 |            4 |               1 |         73 |            1 / 36 |                0 |     2,796.1 |
| `Octagon`（过程内）  |            45 |            4 |               4 |         32 |           25 / 36 |                0 |     2,455.5 |
| `TVPI`（过程内）     |            54 |            4 |               8 |         19 |           32 / 36 |                0 |     2,584.2 |
| `Product`（过程内）  |            56 |            4 |               6 |         19 |           34 / 36 |                0 |     4,159.5 |
| `Product`（过程间）  |        **66** |        **4** |           **6** |      **9** |       **36 / 36** |            **8** |    23,994.6 |

从消融曲线可以看到每一层抽象组件带来的实质收益：

- **非关系区间域到八角形域的跃升**：区间域只能记录常量上下界，面对运行时长度 `n` 时几乎全部访问点都会落入 `UNPROVEN`。引入支持 `x - y <= c` 的八角形域后，涉及前缀和、二分查找与双指针的线性差式都能得到表达，安全证明数大幅上升。
- **八角形域到分簇 TVPI 域的跃升**：面对二叉堆 `2 * u + 1 <= sz`、ZKW 线段树 `p = l + M < 2 * M` 以及 Dinic 容量 `2 * m` 时，单位系数的八角形域无法保存系数为 2 的线性约束。升级到带整数系数的 TVPI 域后，这批倍率访问不仅全部证出安全，连 `heap_sift_down_buggy` 与 `dinic_reverse_edge_odd_bug` 的上界越界也能暴露出来，且得益于变量分簇，总耗时几乎没有增加。
- **叠加同余域归约积的增益**：在 TVPI 基础上加入同余域归约积后，引擎能够证明 `size(cap) == 2 * m` 为偶数，进而触发 `^ 1` 封闭性规则，把 Dinic `cap.at(e ^ 1)` 与 ZKW 线段树 `tree.at(p ^ 1)` 从潜在告警转化为必然安全与冗余检查。
- **开启纯关系过程间分析的增益**：启用自底向上摘要与自顶向下上下文下推后，递归归并排序 `merge_sort_rec` 与前向星 `add_edge_fs` 获得了主调方传入的边界上下文，此前在函数内部孤立分析时无法证明的访问点就能收敛为必然安全，全部安全 `.at()` 检查也随之确认冗余；同时，前向星无向图边数组容量不足的跨函数缺陷在调用点上暴露出来。

同一套 Level 1–8 基准上，三大主流静态分析工具与 `RelBounds` 的横向实测对比如下：

| 基准文件                        | Clang `-Warray-bounds` | Clang Static Analyzer | Cppcheck 2.19 | `RelBounds` 安全证明 | `RelBounds` 缺陷告警 | `RelBounds` 冗余 `.at()` |
| ------------------------------- | ---------------------: | --------------------: | ------------: | -------------------: | -------------------: | -----------------------: |
| `level1_prefix_diff.cpp`        |                      0 |                     0 |             1 |                6 / 8 |                    2 |                    4 / 4 |
| `level2_binary_search.cpp`      |                      0 |                     0 |             0 |                6 / 7 |                    1 |                    6 / 6 |
| `level3_two_pointers_monoq.cpp` |                      0 |                     0 |             2 |              10 / 11 |                    1 |                    7 / 7 |
| `level4_forward_star.cpp`       |                      0 |                     0 |             0 |                6 / 8 |        8（含调用点） |                    2 / 2 |
| `level5_dinic_zkw.cpp`          |                      0 |                     0 |             0 |                4 / 5 |                    1 |                    4 / 4 |
| `level6_dp_traps.cpp`           |                      0 |                     1 |             1 |              16 / 18 |                    2 |                    4 / 4 |
| `level7_heap_bit.cpp`           |                      0 |                     0 |             0 |               5 / 10 |                    2 |                    5 / 5 |
| `level8_mergesort_trace.cpp`    |                      0 |                     0 |             1 |              13 / 18 |                    1 |                    4 / 4 |

横向实测表明，Clang `-Warray-bounds` 在 8 个文件上全部无输出，Clang Static Analyzer 也仅检出了 `level6` 的 `dp[prev]` 负下标。Cppcheck 面对涉及运行时上界关系、二分退出边界、`2 * m` 跨函数计数、奇数容量 `e ^ 1`、二叉堆 `2 * u + 1` 与树状数组 `bit(n)` 的越界缺陷时全部漏报，因为这类问题无法仅靠语法模式和显性负下标检查来判定。`RelBounds` 覆盖了全部上述缺陷，并给出了可核查的数学不变量与全量冗余 `.at()` 审计结果。

### 4. 当前分析边界

在 Level 1–8 全部 85 处访问点中，仍有 9 处因抽象域表达能力或加宽精度限制被保守归入 `UNPROVEN`，主要集中在三类代码模式上：

1. **四变量及以上高维线性不变量**：在 `level8_mergesort_trace.cpp` 的归并循环中，`tmp[k++]` 的上界依赖四变量等式 $k = i + j - \text{mid} - 1$，超出了双变量 TVPI 域的表达范围，因此该访问点被保守标为 `UNPROVEN`。
2. **条件分支内的跨函数诱导变量斜率保持**：在 `level4_forward_star.cpp` 中，无向图安全版 `build_graph_safe_2m` 把两次 `add_edge_fs` 调用放在了循环体的 `if` 分支里，阈值加宽在分支汇合处未能全程保留 `tot - 2 * i <= 0` 这一跨变量斜率约束，因此在安全版的调用点上产生了保守告警。
3. **复杂多级堆别名与未知非常量相乘下标**：当前前端只追踪局部引用与直接容器别名，没有构建跨堆别名的全局指针指向图，因此当容器通过多级堆指针被别名修改时，分析器会保守放宽其长度约束。遇到非常量相乘的二维展平下标（例如 `a[i * cols + j]` 中 `cols` 为未知运行时参数）时，线性关系域同样会将其放宽为无界，相关访问点都会归入 `UNPROVEN`。

---

## 五、代码结构

整个项目不依赖外部 SAT/SMT 求解器，核心 C++20 实现共 **38 个文件、10,015 行代码**（含公共头文件 `include/` 与源码 `src/`），另含单元测试与评测基准套件 **18 个文件、4,092 行代码**（合计 56 个代码文件、14,107 行）。

### 1. 模块规模与职责

| 模块目录                                            | 文件数 | 代码行数 | 核心实现内容                                                                                                                                                                                                      |
| --------------------------------------------------- | -----: | -------: | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `include/relbounds/`                                |     19 |    1,504 | 各模块公共头文件与统一抽象域虚基类接口 `AbstractDomain`                                                                                                                                                           |
| `src/ir/`                                           |      2 |      534 | 内部数值中间表示 `RelIR`、容器幽灵变量语义表 `ContainerModel`                                                                                                                                                     |
| `src/frontend/`                                     |      2 |    1,904 | Clang LibTooling AST/CFG 前端翻译器（短路逻辑拆解、嵌套容器建模、三变量线性子表达式提升、小常量数组区间提取）、调用图构建与 Tarjan 强连通分量分解                                                                 |
| `src/domain/`                                       |      7 |    4,183 | 区间域 `IntervalDomain`、Granger 动态模数同余域 `CongruenceDomain`、128 位精确二维凸多边形 `PlanarPoly`、TVPI 关系域 `TvpiDomain`、动态变量分簇 `PackedTvpi`、八角形基线域 `OctagonDBM` 与归约积 `ReducedProduct` |
| `src/analysis/`                                     |      4 |    1,323 | 过程内不动点引擎 `FixpointEngine`（延迟阈值加宽、变窄、有界迹划分、首末轮必达分析）、过程间关系摘要 `SummaryManager`、自顶向下上下文传播 `TopDownRefiner` 与双审计器 `BoundsAuditor`                              |
| `src/report/` 与 `src/main.cpp`                     |      4 |      567 | 终端彩色诊断输出 `DiagnosticPrinter`、JSON/SARIF 2.1.0 导出器 `SarifExporter`、Graphviz `.dot` 导出器 `DotExporter` 及 CLI 入口                                                                                   |
| `tests/unit/`                                       |      2 |      421 | 14 组 GoogleTest 核心单元测试（覆盖抽象域代数性质、凸包、同余 CRT、TVPI 闭包、迹划分与过程间摘要）                                                                                                                |
| `tests/cp_benchmarks/` 与 `tests/run_benchmarks.py` |     16 |    3,671 | `cp_demo.cpp`、Level 1–8 算法竞赛基准套件、`real_world_bugs.cpp`、`qoj_1`–`qoj_5` 实测案例与自动化评测脚本                                                                                                        |

### 2. 目录树

```text
project/
├── CMakeLists.txt                       # 顶层 CMake 构建配置（LLVM/Clang、relbounds_core、GoogleTest）
├── Dockerfile                           # Ubuntu 26.04 + LLVM/Clang 21 一键复现开发容器
├── outline.md                           # 项目技术说明与复现文档（本文档）
├── docs/
│   └── hero_comparison.png              # 主流工具对比标注首图
├── include/relbounds/                   # 公共头文件（与 src/ 子目录一一对应）
│   ├── ir/                              # RelIR.h, ContainerModel.h
│   ├── frontend/                        # ClangFrontend.h, CallGraphBuilder.h
│   ├── domain/                          # AbstractDomain.h, IntervalDomain.h, CongruenceDomain.h,
│   │                                    # PlanarPoly.h, TvpiDomain.h, PackedTvpi.h,
│   │                                    # OctagonDBM.h, ReducedProduct.h
│   ├── analysis/                        # FixpointEngine.h, SummaryManager.h,
│   │                                    # TopDownRefiner.h, BoundsAuditor.h
│   └── report/                          # DiagnosticPrinter.h, SarifExporter.h, DotExporter.h
├── src/
│   ├── main.cpp                         # CLI 参数解析、编译数据库接入与主流程调度
│   ├── ir/                              # RelIR.cpp, ContainerModel.cpp
│   ├── frontend/                        # ClangFrontend.cpp, CallGraphBuilder.cpp
│   ├── domain/                          # IntervalDomain.cpp, CongruenceDomain.cpp, PlanarPoly.cpp,
│   │                                    # TvpiDomain.cpp, PackedTvpi.cpp, OctagonDBM.cpp, ReducedProduct.cpp
│   ├── analysis/                        # FixpointEngine.cpp, SummaryManager.cpp,
│   │                                    # TopDownRefiner.cpp, BoundsAuditor.cpp
│   └── report/                          # DiagnosticPrinter.cpp, SarifExporter.cpp, DotExporter.cpp
└── tests/
    ├── run_benchmarks.py                # Level 1–8 自动化消融实验与主流工具横向评测脚本
    ├── unit/                            # test_domains.cpp, test_analysis.cpp（14 组 GoogleTest）
    └── cp_benchmarks/                   # cp_demo.cpp, real_world_bugs.cpp, level1–8, qoj_1–5
```
