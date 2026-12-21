# 居延鱼 JuyanFish

小匈汉棋（Xiaohunghan）UCI 引擎。作者 Huorongrong。源码仓库不含权重，运行时通过 EvalFile 加载 XXH NNUE 权重文件；发行版 exe 内置权重，开箱即用。

## 来源与许可

本项目源自 [Pikafish](https://github.com/official-pikafish/Pikafish)（其本身源自 Stockfish），
在 Pikafish 源码基础上修改而来，引擎代码遵循 GNU GPLv3 许可，见 [LICENSE](LICENSE)；
权重为作者 Huorongrong 自训练，单独适用 [WEIGHTS_LICENSE.md](WEIGHTS_LICENSE.md)：
未经作者书面授权禁止一切商业行为，非商业使用允许。
上游 Pikafish 的官方 NNUE 权重不在本仓库内；本仓库权重为自训练权重。

主要修改（2026-12-19）：

- 规则改为小匈汉棋（12×9 棋盘及对应棋子/走法/判和规则）；
- NNUE 评估替换为自有网络：FullThreats 特征 + 512×2 累加器 + 8 个纯总子数输出桶
  （bucket = clamp((C-3)/5, 0, 7)，C 为含双将的总子数）；
- 发行版构建可将权重经 zstd 压缩后内置进可执行文件（`.incbin`，启动时内存
  解压），EvalFile 为空/默认时自动加载内置权重；设置外部 EvalFile 时优先
  外部权重，加载失败回退内置权重并给出警告。源码构建默认不内置权重，
  需设置 EvalFile，未加载权重时引擎会明确警告；
- 引擎名称与内部标识改为 JuyanFish。

## 权重

- 权重不在源码仓库内。作者：Huorongrong。权重协议见
  [WEIGHTS_LICENSE.md](WEIGHTS_LICENSE.md)：未经作者书面授权禁止一切商业行为。
- 发行版 exe 内置权重（zstd 压缩，启动时用源码内 vendoring 的 zstd 解压器
  在内存解压，不依赖系统库）；源码构建如需内置，将 zstd 压缩的权重文件
  放到 `src/` 下并以 `-DXH_EMBED_NNUE_ZST='"<file>.zst"'` 编译。

## 构建

Linux（g++ ≥ 9.3 / clang ≥ 11）：

```sh
cd src
make -j build ARCH=x86-64-avx2   # 按目标机器选 ARCH，见 make help
```

Windows 交叉编译（zig 0.13.0，AVX2）：

```sh
cd src
make -j build ARCH=x86-64-avx2 COMP=mingw CXX="zig c++ -target x86_64-windows-gnu"
```

源码构建产物不内置权重，GUI 中需设置 EvalFile 指向 XXH 权重文件；
`isready` 会打印实际加载的权重来源，未加载时明确警告。

PGO 构建（本机采集 profile 后重编，实测 NPS +3.77% 配对中位数、等节点输出逐项一致）：

```sh
cd src
make -j profile-build ARCH=x86-64-avx2
```

## 2026-12-20 引擎优化

- AVX2 FullThreats 累加器行更新新路径（`src/xh_threat_rows_avx2.h`）：
  AVX2 且非 AVX-512 构建默认开启（`XH_AVX2_THREAT_ROWS=yes`），
  `XH_AVX2_THREAT_ROWS=no` 可关闭；等节点输出与原路径逐项一致，
  实测 NPS +1.44%（16 对交错测量配对中位数）。
- WDL 胜率模型换为自对弈拟合版（6,102 局 1 秒/步，验证 logloss 0.351、
  校准误差 1.03 个百分点），`info ... wdl` 输出随之更新；不影响搜索。
- 搜索完成计数器 `XH_TEST_NODE_COUNTS` 环境变量（仅测试用，默认关）。
- 对照/一致性测试脚本在 `test/`（`xh_speed_ab.py`、`xh_engine_ab.py`、
  `xh_threat_rows_test.cpp`）。

## 使用

UCI 协议：`uci` / `isready` / `position startpos` / `go movetime 1000`。
可选 UCI 选项 `EvalFile` 指向外部 `.nnue` 权重覆盖内置权重。
