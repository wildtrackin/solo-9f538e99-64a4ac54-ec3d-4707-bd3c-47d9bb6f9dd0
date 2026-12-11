# 液流电池削峰配流台（Flow Distribution Console）

一个零外部运行时依赖的网页配流台：用 C++20 实现题目给定的二维毡层—罐耦合模型、32/64 阶对照、`q∈[0,4]` 全程 `c≥m` 的最优正收益寻优，以及可重启保留的状态机；前端为原生 HTML/CSS/JavaScript，由同一个 C++ HTTP 服务托管。可通过 Docker Compose 一键启动。

## 1. 快速启动

```bash
cd /workspace
docker compose up --build
```

打开：

- 控制台：<http://localhost:8080>
- 健康检查：<http://localhost:8080/api/health>

若宿主机 8080 被占用：

```bash
FLOW_PORT=18080 docker compose up --build
# http://localhost:18080
```

Compose 已设置：

- 端口 `${FLOW_PORT:-8080}:8080`；
- 命名卷 `flow-data:/data`，状态文件为 `/data/state.bin`，容器/服务重启后保留 `c64、s、E`；
- 运行时 `mem_limit: 64m`、`memswap_limit: 64m`；
- 内置 `flow-console health` 健康检查，无需在精简运行镜像中安装 curl。

不使用 Docker 时也可本地编译运行：

```bash
g++ -std=c++20 -O3 -ffast-math -fno-finite-math-only \
  -I src src/main.cpp -o /tmp/flow-console

/tmp/flow-console serve \
  --port 8080 \
  --web /workspace/web \
  --state /tmp/flow-state.bin
```

## 2. 一键复现题目验收序列

```bash
./scripts/verify_sequence.sh
```

输出目录默认使用 `$SOLO_CHECK_OUTPUT_DIR`；未设置时自动创建 `/tmp/solo-check.XXXXXXXX`。也可以显式指定：

```bash
./scripts/verify_sequence.sh /path/to/evidence
```

脚本会：

1. 编译 C++ 控制台；
2. 运行内置锚点序列 `flow-console check`；
3. 启动 HTTP 服务；
4. 用 Python 标准库执行完整 API 状态序列并校验题目给出的容差；
5. 保存 `cli-sequence.txt`、`http-sequence-summary.json`、完整请求证据、服务日志和内存采样。

最近一次在本交付环境中的结果为 `HTTP_SEQUENCE_CHECK=PASS`，16 项断言全部通过（证据见 `evidence/`）：

| 步骤 | 题目锚点 | 本实现（64 阶） | 32 阶对照 | 判定 |
|---|---:|---:|---:|---|
| `m=0.16, (U,τ)=(0.8,1.5)` | `q*=0.78` | `q*=0.779737`（两位小数即 0.78） | 同 q | q 偏差 0.0003 |
| 同上，`ΔE` | `0.721` | `0.720332` | `0.720005` | 偏差 < 6e-3 |
| 同上，罐 `s` | `0.822` | `0.821880` | `0.822379` | 偏差 < 6e-3 |
| 续算 `(0.6,1)`，`m=0.16` | 拒绝并保原态 | `no_feasible_q`；q=4 时最低 c 仍低于 0.16 | 同结论 | 状态 E/s/cMin 完全不变 |
| 补罐 `s=1` 后 `(0.8,1)` | `q*=1.05` | `q*=1.050000` | 同 q | 与锚点一致 |
| 补罐后 `ΔE` | `0.296` | `0.295221` | `0.294736` | 偏差 < 6e-3 |
| 补罐后 `s` | `0.783` | `0.783179` | `0.783815` | 偏差 < 6e-3 |

两个已采纳工况的离散守恒残差均为机器精度量级（32/64 阶约 `1e-15`，JSON 中以科学计数法输出），满足题目 `≤1e-7`。验证时服务进程 RSS 约 3.8 MiB；题目序列 HTTP 调用中最慢后端寻优为 867.5 ms（wall 868.9 ms）。对 `τ=2`、`m=0.3` 等更重的通用边界组合，本地参数扫描中单次寻优约 1.22 s，仍低于 1.5 s 目标。

## 3. 模型与离散实现

### 3.1 给定方程

毡层区域为 `Ω=[0,1]^2`，初始全场 `c=1`；罐初始 `s=1`；累计能量 `E=0`。

对 `y<0.5` 的下半区：

- 法向/流向速度取 `v=2q`；
- 反应系数 `k=1`。

其余区域 `y≥0.5`：

- `v=0`；
- `k=3`。

反应项：

\[
j=(1.4-U)kc.
\]

毡内输运方程：

\[
c_t+vc_x=0.2\nabla^2 c-j.
\]

`x=0` 的下半区使用给定 Danckwerts 型总通量条件：

\[
2qc-0.2c_x=2qs.
\]

其余壁面法向导数为 0；`x=1` 保持零扩散法向导数，但保留出口对流通量。罐方程和能量为：

\[
2s_t=\int_0^1 v c(1,y)\,dy-qs,
\]

\[
\Delta E=\int_0^\tau\left(U\iint_\Omega j\,dA-0.04q^2\right)dt.
\]

离散恒等式为：

\[
2s(t)+\iint_\Omega c(t)\,dA
=3-\int_0^t\iint_\Omega j\,dA\,dt,
\]

因此检查：

\[
\left|(2s_0+C_0)-(2s+C)-\int\!\!\int j\,dt\right|\le 10^{-7}.
\]

### 3.2 数值方法

- `N=32` 与 `N=64` 均使用单元中心有限体积网格；因为两者都是偶数，`y=0.5` 正好对齐下半区/上半区界面。
- 扩散采用中心差分；对流采用迎风通量。`x=0` 下半区直接把题目给出的总通量 `2qs` 作为边界流入通量，`x=1` 扩散梯度置零、对流出口取末单元值。
- 时间推进为带 CFL/正性安全系数的显式 Euler，步长按 `q=4、N=64、U=0.5` 的最严组合选择；实际步长由 `τ/ceil(τ/dt_max)` 调整。
- 罐、能量与单元更新使用同一时间层的 `J=∬j` 和出口通量，因此离散质量平衡达到浮点舍入精度。
- 每次仿真记录全时空 `c_min` 及其时间/位置、期末 `s`、`ΔE`、守恒残差、步数和耗时。

### 3.3 q* 寻优与状态提交

对每个请求 `(m,U,τ)`：

1. 校验 `m∈(0,0.8]`、`U∈[0.5,1.4]`、`τ∈(0,2]`；越界返回 400 且不改状态。
2. 从当前持久化的 64 阶 `c64` 做 2×2 平均得到 32 阶初场。
3. 在 32 阶上扫描 `q=0,0.1,...,4`（41 点），得到 `ΔE(q)`、`s(q)`、`c_min(q)` 和可行性。
4. 先在 32 阶上用黄金分割细化经济峰值（计算很便宜），定位寻优盆地；再在其 ±0.06 的窄区间内用 64 阶做 3 轮黄金分割（初始两点加 3 次更新，共 5 次细格仿真）。
5. 若廉价峰值不满足 `c_min≥m`，用粗扫交叉括号在 64 阶上评估端点并做最多 3 次二分（通常共 5 次细格仿真）得到可行下限 `q_root`（本模型中最低浓度随 q 单调上升，可行集为 `[q_root,4]`）；若细格端点因网格差仅差极小量，则把上界扩大 0.1 后继续，极端不一致时回退到 `[0,4]`。若 32 阶全扫描均不可行，则只额外确认一次 64 阶 `q=4` 即拒收。
6. 选择满足全程约束且 `ΔE>0` 的最大收益 q*，再做一次确定性 64 阶最终仿真和同 q 的 32 阶对照。
7. **只有最终细格校验通过才原子提交** `c64、s、E` 并写入 `/data/state.bin`、追加审计记录。无解或无正收益时返回 `accepted:false`，内存与磁盘状态均保持请求前值。

“补罐”只执行 `s=1`，保留 `c64` 与累计 `E`；“复位”恢复 `c=s=1、E=0` 并清空审计记录。

## 4. HTTP API

所有请求/响应均为 JSON；前端使用同源相对路径。

### `GET /api/health`

健康检查与当前状态摘要。

### `GET /api/state?field=1`

返回持久化状态；带 `field=1` 时额外返回长度 4096 的 `c64` 数组，供网页热图绘制。

### `POST /api/solve`

请求：

```json
{ "m": 0.16, "U": 0.8, "tau": 1.5 }
```

也接受别名 `threshold/minC`、`u/voltage`、`τ/T/duration`。

成功响应的关键字段：

```json
{
  "ok": true,
  "accepted": true,
  "status": "accepted",
  "qStar": 0.779737,
  "qConstraint": null,
  "qEconomic": 0.779737,
  "grids": {
    "32": { "n": 32, "deltaE": 0.720005, "s": 0.822379, "cMin": 0.180276,
             "conservationError": "2.66e-15", "steps": 1376 },
    "64": { "n": 64, "deltaE": 0.720332, "s": 0.821880, "cMin": 0.180209,
             "conservationError": "2.22e-15", "steps": 5335 }
  },
  "table": [
    { "n": 32, "deltaE": 0.720005, "s": 0.822379, "cMin": 0.180276 },
    { "n": 64, "deltaE": 0.720332, "s": 0.821880, "cMin": 0.180209 }
  ],
  "coarseScan": [ /* 41 个 q 点 */ ],
  "fineTrace": [ /* 64 阶局部细化点 */ ],
  "cumulativeE": 0.720332
}
```

无可行 q 时 HTTP 仍为 200：

```json
{ "ok": true, "accepted": false, "status": "no_feasible_q",
  "message": "q∈[0,4] 内全程最低浓度仍低于 m；按规则拒收并保留原态。" }
```

参数越界时 HTTP 400，且状态不变。

### `POST /api/refill`

补罐：`s=1`，保留 `c64` 与 `E`。

### `POST /api/reset`

复位：`c=s=1、E=0`。

### `POST /api/evaluate`

只试算固定 q，不提交状态：

```json
{ "n": 64, "q": 1.05, "U": 0.8, "tau": 1, "m": 0.16 }
```

### 命令行

```bash
flow-console check [--output report.txt]   # 内置题目序列与锚点断言
flow-console health [--port 8080]          # Compose healthcheck 使用
flow-console serve [--port 8080] [--web web] [--state data/state.bin]
```

## 5. 网页功能

- 滑块/数字输入联动 `m、U、τ`，并做域校验；
- 一键求解并展示 `q*`、32/64 阶 `ΔE/s/c_min/守恒残差/步数/耗时`；
- 双轴扫描图：`ΔE(q)`、`c_min(q)`、`m` 阈值和 `q*`；
- 64×64 期末浓度热图及最低浓度单元标记；
- 41 点 32 阶扫描明细表；
- 累计 E、罐 s、最低 c 的持久状态条；
- 补罐、复位、审计历史；
- “播放题目验收序列”按钮，自动执行复位→第一工况→拒收续算→补罐→第三工况，并按锚点容差提示。

前端不依赖 CDN 或任何外部资源，适用于离线/受限网络环境。

## 6. 目录

```text
/workspace
├── Dockerfile
├── docker-compose.yml
├── .dockerignore
├── .gitignore
├── README.md
├── src/
│   ├── flow_core.hpp        # 有限体积求解器、状态、q* 优化器
│   └── main.cpp             # HTTP 服务、JSON API、CLI check/health
├── web/
│   ├── index.html
│   ├── styles.css
│   └── app.js
├── scripts/
│   ├── verify_sequence.sh   # 编译 + CLI + HTTP 全序列验证
│   └── http_sequence_check.py
└── evidence/                 # 复现实验证据（由验证脚本复制/生成）
```

## 7. 数值与验收说明

本实现按题面方程直接离散，未把示例数值硬编码为返回结果；示例序列由通用求解器和优化器算出。不同时间步长、迎风/中心格式或参考实现的网格细节会造成约 `1e-3` 量级差异，题目给出的 `±0.02`（q）与 `±6e-3`（指标）容差可覆盖这些离散差异。若需要更高精度，可在 `src/flow_core.hpp` 中降低 `SimConfig::cflSafety` 或增加黄金分割/二分次数；当前默认参数已满足给定运行资源目标。
