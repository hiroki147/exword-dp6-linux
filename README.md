# DP6 Linux

CASIO EX-word（DP6 / XD-D4800）で Linux を動かすためのカーネルとローダ。

- カーネル: Linux 6.18.65（ビッグエンディアン SH-4A、`mach-dp6`）
- rootfs: Buildroot が作る BusyBox の initramfs（sh4aeb + musl、静的）
- 起動すると画面にコンソールが出て、BusyBox ash の `dp6#` プロンプトになる

> **注意**: 自己責任で使う。本体のファームウェアは書き換えない（ローダは SD の
> カーネルを読んで実行するだけ）が、起動後はローダに戻れない。電源キーか電池を抜いて
> 止める。動作確認した機種・ファームウェア以外では動かないことがある。

## 必要なもの

- CASIO EX-word DP6（XD-D4800）。確認したファームウェアの版は未記録
- SD カード（FAT）
- [libexword](https://github.com/brijohn/libexword) の `exword` / `dict` コマンド

## インストール

1. ローダを本体に入れる。

   ```sh
   sudo exword
   dict install KBOOT
   ```

   （`KBOOT/` をそのまま使う。中身は `dp6ldr.d01` とメタデータ。）

2. `dp6kern.bin` を SD カードの**ルート**に置く。ローダは `\\crd0\dp6kern.bin`
   を読む。

3. 本体のメニューから「DP6 Linux Loader」を起動する。
   - ヘッダとチェックサムを確認して、見つけた内容を画面に出す。
   - ENTER でカーネルを起動する。**戻れない。**
   - ブートログのあと `DP6 Linux (BusyBox init)` と出て `dp6#` になる。

## 動かないとき

画面の最後の状態を写真に撮る。どこで止まったかで原因が分かる。

- `not a DP6KIMG1 image` … `dp6kern.bin` が違う（古い、または壊れている）
- `size mismatch` … ファイルが途中で切れている。コピーし直す
- `Put dp6kern.bin in the SD card root.` … 置き場所が違う

## ビルド

PC（Ubuntu/Mint）で行う。詳しくは [BUILDING.txt](BUILDING.txt)。

```sh
# カーネルと BusyBox の initramfs（初回は1時間前後）
bash linux/build.sh all
# -> build/linux/out/dp6kern.bin
```

ローダは devkitSH4 と libdataplus が要る。

```sh
export DEVKITSH4=<devkitSH4 のパス>
export DEVKITPRO=<devkitPro のパス>
make -C loader dist
# -> loader/build/{ja,cn}/KBOOT
```

版・取得元・チェックサムは [third_party/deps.lock](third_party/deps.lock)、
依存の一覧は [third_party/DEPENDENCIES.md](third_party/DEPENDENCIES.md) にある。

## 参考にしたもの

DP10（XD-Y6500 / XD-JTY6030）向けの [kuroma6666/exword-dp10-linux](https://github.com/kuroma6666/exword-dp10-linux) を参考にした。ビルドの流れ（Buildroot で sh4aeb + musl のツールチェーンと BusyBox の initramfs を作る）、DP10 のボード対応、ローダの構成などは、このプロジェクトを土台にしている。

## ライセンスとソース

本リポジトリは GPL-2.0-only（[LICENSE](LICENSE)）。配布するバイナリの対応ソースは
このリポジトリの、リリースと同じタグである。同梱物の内訳は [NOTICE.md](NOTICE.md)。

Linux カーネル・BusyBox・musl のソースは、それぞれの上流と、このリポジトリの
`linux/overlay` / `linux/patches` / `third_party/deps.lock` から再現できる。
