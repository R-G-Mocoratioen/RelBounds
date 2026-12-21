# RelBounds

`RelBounds` 是一款面向现代 C++（C++17/20）的静态越界与冗余边界检查审计工具。工具基于 Clang 抽象语法树（AST）与控制流图（CFG）前端，并在底层完全以纯 C++20 自实现了**变量分簇双变量线性不等式域（TVPI）**、**Granger 动态模数同余域（Congruence）**、**归约积（Reduced Product）**以及**无外部求解器的纯关系过程间函数摘要**，可在一次扫描中同时验证原生数组、堆指针及常见 STL 容器/视图的下标安全性，并审计可安全消除的冗余 `.at()` 与显式边界判断。

详细设计文档见 [plan.md](plan.md)。

---

## 一、实现工作总结

整个项目采用分层模块化架构，不引入任何外部 SAT/SMT 求解器，全部代码共约 **9,600 行核心 C++20 代码**，另含单元测试与 8 级算法竞赛基准套件：

| 模块目录                        | 文件数 | 代码行数 | 核心实现内容                                                                                                                                                                                                                                                                                                      |
| ------------------------------- | -----: | -------: | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `include/relbounds/`            |     18 |    1,503 | 各模块公共头文件与统一抽象域接口 `AbstractDomain`                                                                                                                                                                                                                                                                 |
| `src/ir/`                       |      2 |      530 | 内部数值中间表示 `RelIR`、容器幽灵变量模型 `ContainerModel`（支持 `vector`、`array`、`span`、`string`、`string_view`、原生数组与 `new[]`/`malloc` 堆指针）                                                                                                                                                        |
| `src/frontend/`                 |      2 |    1,734 | Clang LibTooling AST/CFG 前端翻译器（支持短电路 `&&`/`                                                                                                                                                                                                                                                            |  | ` 条件提取、二维数组/嵌套容器长度建模、三变量公共线性子表达式提升与小常量数组区间提取）、调用图构建与 Tarjan 强连通分量（SCC）分解 |
| `src/domain/`                   |      7 |    4,162 | 区间域 `IntervalDomain`、Granger 任意整数模数同余域 `CongruenceDomain`、精确 128 位整数二维半平面凸多边形 `PlanarPoly`、TVPI 关系域与平面传递闭包 `TvpiDomain`、动态变量分簇 `PackedTvpi`、八角形基线域 `OctagonDBM`，以及整合位运算（`^ 1`、`& 1`、`>> 1`、`x & -x`）与向零截断取模语义的归约积 `ReducedProduct` |
| `src/analysis/`                 |      4 |    1,102 | 过程内不动点求解器 `FixpointEngine`（延迟加宽、自动阈值收集、下降变窄、布尔标志有界迹划分与首轮迭代越界检测）、纯关系过程间摘要引擎 `SummaryManager`、自顶向下上下文传播器 `TopDownRefiner`，以及越界与冗余检查审计器 `BoundsAuditor`                                                                             |
| `src/report/` 与 `src/main.cpp` |      4 |      567 | 终端彩色诊断输出 `DiagnosticPrinter`、JSON 与 SARIF 2.1.0 导出器 `SarifExporter`、带程序点不变量标注的 Graphviz `.dot` 导出器 `DotExporter` 及 CLI 入口                                                                                                                                                           |
| `tests/unit/`                   |      2 |      421 | 14 组 GoogleTest 核心单元测试（覆盖抽象域格性质、平面凸包、同余 CRT、TVPI 闭包、迹划分与过程间摘要）                                                                                                                                                                                                              |
| `tests/cp_benchmarks/`          |      9 |      445 | 综合 Demo `cp_demo.cpp`、Level 1–8 算法竞赛 C++ 渐进评测套件与自动化消融/横向对比脚本 `tests/run_benchmarks.py`                                                                                                                                                                                                   |


### 关键技术亮点

1. **绕过 STL 模板展开的幽灵变量建模**：直接在 Clang AST/CFG 层将 `std::vector`、`std::span`、`std::array`、`std::string` 与原生/堆数组映射为 `size(v)`、`cap(v)`、`len(s)`、`alloc(p)`、`offset(p)` 幽灵数值维度，精确区分 `reserve()` 与 `resize()` 的语义差异，避免分析数千行 `<vector>` 底层实现。
2. **精确 128 位整数二维凸多边形与变量分簇 TVPI**：`PlanarPoly` 全程使用 `__int128` 实现极角排序、半平面交规约、有界/无界精确二维凸包合并与整数格点收紧，零浮点误差。通过 `PackedTvpi` 按变量共现关系动态分簇，并在 `TvpiDomain` 中对 `a x + b y <= c` 执行双变量 Fourier-Motzkin 平面传递闭包，能够原生证明 `2 * i + 1 < 2 * n`、二叉堆 `2 * u + 1 <= sz` 与 ZKW 线段树 `p = l + M < 2 * M` 等带系数线性关系。
3. **TVPI 与 Granger 同余域的归约积协同**：`CongruenceDomain` 支持动态推导的任意 64 位整数模数，并凭借 $O(\log m)$ 的有限上升链高度直接收敛。在归约积 `ReducedProduct` 中，同余信息可收紧 TVPI 整数边界，并在偶数上界 $U \equiv 0 \pmod 2$ 条件下推出区间 $[0, U - 1]$ 对按位异或 `^ 1` 封闭，从而在纯抽象域内证明 Dinic 网络流反向边 `e ^ 1` 与 ZKW 线段树兄弟节点 `p ^ 1` 的访问安全性，同时在奇数容量 `2 * m + 1` 下准确检出潜在越界。
4. **纯关系过程间摘要与自顶向下上下文传播**：`SummaryManager` 沿 Tarjan 逆拓扑序为每个函数构建入口副本与修改后出口变量之间的 TVPI 关系投影（例如自动为链式前向星加边函数推导出 `tot_out == tot_in + 1` 及参数越界前置条件），随后由 `TopDownRefiner` 将主调上下文下推至被调函数与递归函数（如递归归并排序 `merge_sort_rec`），在不依赖人工注解的前提下大幅减少内部辅助函数的误报。
5. **有界迹划分与首轮迭代越界捕获**：`FixpointEngine` 按布尔标志变量值分开维护路径状态，使 `bool found = false; ... if (found) a.at(pos);` 保持 `found == true` 与 `0 <= pos < size(a)` 的关联；同时单独记录循环首次到达检查点前的未加宽状态，可直接将滚动数组 `prev = (i - 1) % 2` 在 `i == 0` 时的 `-1` 负下标与单调队列 `head <= tail` 处的 `tail - 1 == -1` 精准定性为 `PROVED_OOB`。

---

## 二、构建与运行方式

### 1. 环境准备（Docker）

项目根目录提供了基于 `ubuntu:26.04`（LLVM/Clang 21.1.8、CMake 4.2、Ninja、lld、GoogleTest、nlohmann/json、Cppcheck、Graphviz）的 [Dockerfile](Dockerfile)：

```bash
docker build --pull=false -t relbounds-dev .
```

### 2. 编译与运行单元测试

在容器内使用 CMake + Ninja 构建并执行 GoogleTest 测试套件（推荐将构建目录放在容器内部 `/build` 以加快跨盘 IO）：

```bash
docker run --rm -v "$PWD:/workspace" -v relbounds-build:/build relbounds-dev bash -c '
  cmake -S /workspace -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
  cmake --build /build -j$(nproc)
  ctest --test-dir /build --output-on-failure
'
```

实测 14 项单元测试全部通过，总耗时 **0.04 秒**。

### 3. 命令行用法

```bash
# 1. 分析单个 C++20 源文件（开启过程间摘要、冗余检查审计并打印函数摘要）
./relbounds tests/cp_benchmarks/cp_demo.cpp --interproc --audit-redundant --dump-summaries -- -std=c++20

# 2. 通过 compile_commands.json 分析多文件工程并导出 SARIF 2.1.0 报告
./relbounds -p target_project/build/compile_commands.json target_project/src/*.cpp \
    --interproc --format=sarif -o report.sarif

# 3. 切换抽象域开展精度对比，或导出带不变量的 Graphviz CFG 图
./relbounds tests/cp_benchmarks/cp_demo.cpp --domain=product --dump-dot=demo.dot -- -std=c++20
dot -Tsvg demo.dot -o demo.svg

# 4. 一键运行 Level 1–8 算法竞赛基准、消融实验与开源工具横向对比
python3 tests/run_benchmarks.py --mode=all
```

支持的核心选项包括 `--domain=interval|octagon|tvpi|product`、`--interproc` / `--no-interproc`、`--audit-redundant`、`--trace-depth=N`、`--format=text|json|sarif`、`-o <file>`、`--only-warnings`、`--dump-summaries`、`--dump-invariants`、`--dump-ir` 与 `--dump-dot=<file>`。

---

## 三、实测评测结果

以下数据均在 `relbounds-dev` 容器（Ubuntu 26.04，Clang 21.1.8，Cppcheck 2.19.0）中实际运行 `tests/run_benchmarks.py --mode=all` 测得。

### 1. 综合 Demo（`tests/cp_benchmarks/cp_demo.cpp`）实测表现

- **链式前向星无向图加边**：自动生成摘要 `add_edge -> { tot_out - tot_in == 1, req: 0 <= tot < size(to), 0 <= u < size(head) }`；通过自顶向下传播证明 `add_edge` 内部 `head[u]` 安全，同时在主调方循环调用点精准报出 `to` 与 `nxt` 数组因未乘 2 导致的 `POTENTIAL_OOB`。
- **Dinic 反向边 `e ^ 1`**：利用 `size(cap) == 2*m` 与 `size(cap) == 0 (mod 2)` 证明 `cap.at(e ^ 1)` 为 `PROVED_SAFE [REDUNDANT_CHECK]`。
- **手写二分查找**：证明循环内 `a.at(mid)` 为 `PROVED_SAFE [REDUNDANT_CHECK]`，同时精准指出循环退出后漏判 `l < n` 的 `a[l]` 满足 `l - size(a) <= 0`（`POTENTIAL_OOB`）。
- **滚动数组负数取模**：精准识别 `(i - 1) % 2` 在 `i == 0` 处得到 `prev == -1`，将 `dp[prev]` 判定为 `PROVED_OOB`，并证明 `dp[i & 1]` 与 `dp[(n - 1) & 1]` 为 `PROVED_SAFE`。

### 2. 抽象域与过程间分析消融实验（Level 1–8 共 85 处访问点、36 处 `.at()` 检查）

| 配置                 | `PROVED_SAFE` | `PROVED_OOB` | `POTENTIAL_OOB` | `UNPROVEN` | 冗余 `.at()` 检出 | 跨函数调用点告警 | 总耗时 (ms) |
| -------------------- | ------------: | -----------: | --------------: | ---------: | ----------------: | ---------------: | ----------: |
| `Interval`（过程内） |             7 |            3 |               1 |         74 |            1 / 36 |                0 |       933.4 |
| `Octagon`（过程内）  |            45 |            3 |               4 |         33 |           25 / 36 |                0 |       955.9 |
| `TVPI`（过程内）     |            54 |            3 |               8 |         20 |           32 / 36 |                0 |     1,037.6 |
| `Product`（过程内）  |            56 |            3 |               6 |         20 |           34 / 36 |                0 |     1,652.5 |
| `Product`（过程间）  |        **66** |        **3** |           **6** |     **10** |       **36 / 36** |            **8** |    10,305.3 |

消融数据直接验证了各层组件的递增贡献：从非关系区间域升至八角形域使安全证明数由 7 跃升至 45；升级至带系数 TVPI 后再增至 54（覆盖二叉堆 `2 * u + 1`、ZKW 线段树 `2 * M` 与 Dinic `2 * m`）；叠加同余归约积后进一步证明了 `e ^ 1` 与 `p ^ 1` 的安全性；启用纯关系过程间摘要与自顶向下上下文传播后，安全证明总数达到 66，全部 36 处安全 `.at()` 检查均被识别为冗余，同时检出了跨函数无向图边数组容量不足缺陷。

### 3. 开源工具横向实测对比（Level 1–8）

| 基准文件                        | Clang `-Warray-bounds` | Clang Static Analyzer | Cppcheck 2.19 | `RelBounds` 安全证明 | `RelBounds` 缺陷告警 | `RelBounds` 冗余 `.at()` |
| ------------------------------- | ---------------------: | --------------------: | ------------: | -------------------: | -------------------: | -----------------------: |
| `level1_prefix_diff.cpp`        |                      0 |                     0 |             1 |                6 / 8 |                    2 |                    4 / 4 |
| `level2_binary_search.cpp`      |                      0 |                     0 |             0 |                6 / 7 |                    1 |                    6 / 6 |
| `level3_two_pointers_monoq.cpp` |                      0 |                     0 |             2 |              10 / 11 |                    1 |                    7 / 7 |
| `level4_forward_star.cpp`       |                      0 |                     0 |             0 |                6 / 8 |        8（含调用点） |                    2 / 2 |
| `level5_dinic_zkw.cpp`          |                      0 |                     0 |             0 |                4 / 5 |                    1 |                    4 / 4 |
| `level6_dp_traps.cpp`           |                      0 |                     1 |             1 |              16 / 18 |                    1 |                    4 / 4 |
| `level7_heap_bit.cpp`           |                      0 |                     0 |             0 |               5 / 10 |                    2 |                    5 / 5 |
| `level8_mergesort_trace.cpp`    |                      0 |                     0 |             1 |              13 / 18 |                    1 |                    4 / 4 |

实测中，Clang 21 的 `-Warray-bounds` 在全部 8 个文件上均无输出；Clang Static Analyzer（`core,security.ArrayBound`）仅在 `level6` 检出 `dp[prev]` 负下标 1 处缺陷；Cppcheck 检出了 4 处显性负下标或空容器错误（`pref[l - 1]`、`q[tail - 1]`、`dp[prev]`、`out[0]`），但遗漏了全部涉及运行时上界关系、二分退出边界、`2 * m` 跨函数计数、奇数容量 `e ^ 1`、二叉堆 `2 * u + 1` 与树状数组 `bit(n)` 的越界缺陷。`RelBounds` 不仅覆盖了上述缺陷，还给出了可检查的数学不变量与 36 处冗余 `.at()` 证明。

### 4. 真实开源 C++ 缺陷与 CVE 实测对照（`tests/cp_benchmarks/real_world_bugs.cpp`）

为检验工具在真实历史缺陷上的能力，项目在 [real_world_bugs.cpp](tests/cp_benchmarks/real_world_bugs.cpp) 中收录了 5 个公开可查的开源 C++ 越界缺陷及其官方修复补丁，并在同一容器环境里与三大主流工具做了横向实测（运行命令：`./relbounds tests/cp_benchmarks/real_world_bugs.cpp --interproc --audit-redundant --dump-summaries -- -std=c++20`）：

| 真实开源缺陷 / CVE                                                                       | 来源项目与位置                                            | Clang `-Warray-bounds` | Clang Static Analyzer | Cppcheck 2.19 |                            `RelBounds`（耗时 295.5 ms）                             |
| ---------------------------------------------------------------------------------------- | --------------------------------------------------------- | :--------------------: | :-------------------: | :-----------: | :---------------------------------------------------------------------------------: |
| **CVE-2026-48689**（`shift + len > max_size + 1` 三变量堆越界写）                        | `pavel-odintsov/fastnetmon` (`dynamic_binary_buffer.hpp`) |         未检出         |        未检出         |    未检出     |  **检出 `POTENTIAL_OOB`**（`-size(storage) + last <= 0`），官方补丁 `PROVED_SAFE`   |
| **CVE-2023-40296**（跨函数 `recvfrom` 返回 `BUFFER_SIZE` 后写 `tempBuffer[len] = '\0'`） | `eminfedar/async-sockets-cpp` (`udpsocket.hpp`)           |         未检出         |         检出          |    未检出     |    **检出 `POTENTIAL_OOB`**（摘要 `ret <= max_len_in`），官方补丁 `PROVED_SAFE`     |
| **CWE-125**（`frame_id > frames_.size()` 成员容器 off-by-one 越界读）                    | `ros/geometry2` (commit `729a6531`)                       |         未检出         |        未检出         |     检出      | **检出 `POTENTIAL_OOB`**（`frame_id - size(frames_) <= 0`），官方补丁 `PROVED_SAFE` |
| **CWE-193**（`n - start > MAX_FORMAT_LEN` 后写 `fmt[diff + 2]`）                         | `albertodemichelis/squirrel` (`sqstdstring.cpp`)          |         未检出         |        未检出         |     检出      |  **检出 `POTENTIAL_OOB`**（`0 <= diff <= 20, len == 22`），官方补丁 `PROVED_SAFE`   |
| **Issue #200**（`buffer.reserve(length)` 误代 `resize` 导致空容器下标写）                | `uglyDwarf/linuxtrack` (`hashing.h`)                      |         未检出         |        未检出         |     检出      |        **检出 `PROVED_OOB`**（`size(buffer) == 0`），官方补丁 `PROVED_SAFE`         |

其中 **FastNetMon（CVE-2026-48689）** 的三变量容量守卫 `shift + len > max_size + 1` 耦合了动态容器长度，Clang `-Warray-bounds`、Clang Static Analyzer 与 Cppcheck 均未给出任何越界告警，而 `RelBounds` 借助三变量公共子表达式提升、TVPI 关系域与容器幽灵变量准确捕获了该越界路径，并在移除 `+ 1` 的官方修复版本上给出了 `PROVED_SAFE` 与冗余 `.at()` 证明。全文件 16 处访问点实现 **0 误报、0 `UNPROVEN`**。

---

## 四、当前边界与后续改进方向

1. **三变量及以上高维线性不变量**：在 `level8_mergesort_trace.cpp` 的归并循环中，`a[i]`、`a[j]`、`a.at(p)` 与 `tmp.at(p)` 均已证明安全，但 `tmp[k++]` 涉及四变量关系 $k = i + j - \text{mid} - 1$，超出双变量 TVPI 表达能力，因此被保守标记为 `UNPROVEN`。后续可针对归并类偏移量自动引入组合辅助维度或按簇对接轻量多面体域。
2. **条件分支内的跨函数诱导变量加宽精度**：在 `level4_forward_star.cpp` 中，当循环体内的 `add_edge_fs` 位于条件分支内部时，`build_graph_safe_2m` 的调用点在阈值加宽后仍会出现保守告警；后续可通过在 `PlanarPoly::widen` 中引入跨变量斜率保持策略（保留 `tot - 2 * i <= 0` 直到循环退出）进一步消除此类保守告警。
3. **复杂指针别名与非线性索引**：当前前端仅追踪局部引用与直接容器别名，不涉及跨堆别名的复杂指向图；对于非常量相乘下标（如 `a[i * cols + j]` 中 `cols` 未知），TVPI 会保守放宽为无界并将对应访问归入 `UNPROVEN`。
