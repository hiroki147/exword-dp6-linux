# dp6gui

X を使わない、フレームバッファ直描きの小さな GUI です。DP6 の
`/dev/fb0`（528×320 / RGB565）に描き、タッチとキーボードを
`/dev/input/event*` から読みます。

## 機能

- ウィンドウ（タイトルバーのドラッグ、重ね順、×で閉じる）
- ボタン、タップ、時計、タッチ軌跡
- キーボード操作: TAB/F6 でフォーカス移動、矢印でウィンドウ移動、
  ENTER で中央をタップ、ESC または電源キーで終了

## ビルド

PC 側のホスト描画テスト:

```sh
cd apps/gui
make test          # -> ../../work/gui-frames/frame*.ppm
```

DP6 用（Buildroot のツールチェーンを使用）:

```sh
make               # -> ./dp6gui（静的 sh4aeb/musl）
```

ツールチェーンの場所が違う場合:

```sh
make CROSS=/path/to/sh4aeb-buildroot-linux-musl-
```

`dp6kern.bin` を作り直すと、`linux/rootfs-dp6-post-build.sh` が
`dp6gui` を rootfs の `/usr/bin` に入れます。

## 実行

DP6 の Linux で:

```sh
dp6gui
```

`/dev/fb0` と `/dev/input/event*` が無い場合は起動しません。タッチは
`mach-dp6` のタッチドライバ（`touch.c`）が evdev に出す `ABS_X` /
`ABS_Y` / `BTN_TOUCH` を使います。ドライバが未校正の間はキーだけで
操作できます。

## フォント

`font8x8.h` は Linux カーネルの `lib/fonts/font_8x8.c` から抽出した
8×8 VGA フォントです（GPL-2.0）。
