# 居延鱼 JuyanFish

小匈汉棋（Xiaohunghan）UCI 引擎，内置自训练 NNUE 权重，开箱即用，无需在 GUI 里设置 EvalFile。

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
- 权重内置进可执行文件（`.incbin`），EvalFile 为空/默认时自动加载内置权重；
  设置外部 EvalFile 时优先外部权重，加载失败回退内置权重并给出警告；
- 引擎名称与内部标识改为 JuyanFish。

## 权重

- `weights/teacher8.nnue`（69,919,392 字节）
- sha256: `400ce2731095cd713400fa780273db9677da7e1dc04a405b9fe83e6a107474b2`
- 构建时同一文件以 `src/embedded_teacher8.nnue` 内嵌进 exe。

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

产物 `juyanfish` / `juyanfish.exe` 已内置 teacher8 权重，GUI 直接加载即可；
`isready` 会打印实际加载的权重来源。

## 使用

UCI 协议：`uci` / `isready` / `position startpos` / `go movetime 1000`。
可选 UCI 选项 `EvalFile` 指向外部 `.nnue` 权重覆盖内置权重。
