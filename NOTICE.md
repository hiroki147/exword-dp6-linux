# 同梱物とライセンス

このリポジトリと、配布するバイナリ（`dp6kern.bin`、ローダ）に含まれるもの、そのライセンス、対応するソースの場所をまとめる。断りが無いものは本リポジトリのソース（GPL-2.0-only）である。

## バイナリに含まれるもの

| 同梱物 | 含まれるもの | ライセンス | 対応ソース |
|---|---|---|---|
| `dp6kern.bin` | Linux カーネル 6.18.65 + `linux/overlay` + `linux/patches` | GPL-2.0-only（Linux-syscall-note つき） | 本リポジトリ + <https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.65.tar.xz> |
| `dp6kern.bin` | BusyBox 1.38.0（initramfs） | GPL-2.0-only | Buildroot が取得（<https://busybox.net>） |
| `dp6kern.bin` | musl（静的リンク） | MIT | <https://musl.libc.org> |
| `rootfs.ext2` | BusyBox 1.38.0、musl | GPL-2.0-only / MIT | Buildroot が取得（<https://busybox.net>、<https://musl.libc.org>） |
| `rootfs.ext2` | Xorg、twm、xterm、tslib、eudev、util-linux、libjpeg、ncurses | MIT / X11 / GPL-2.0-only / LGPL-2.1-or-later など | Buildroot が取得（各上流） |
| `rootfs.ext2` | nano 9.0 | GPL-3.0-or-later | Buildroot が取得（<https://www.nano-editor.org>） |
| `rootfs.ext2` | `dp6gui`（`apps/gui`）、`dp6play`（`apps/play`）、`dp6sleep`（`apps/sleep`）と `linux/rootfs-overlay-dp6` | GPL-2.0-only | 本リポジトリ |
| ローダ `*.d01` | 本リポジトリの `loader/` | GPL-2.0-only | 本リポジトリ |
| ローダ `*.d01` | libc サブセット（Gnuboy EX 由来） | GPL-2.0-only | <https://github.com/brijohn/gnuboy-ex> |
| ローダ `*.d01` | `libdataplus`（静的リンク） | **上流に明示的なライセンス表記なし** | <https://github.com/brijohn/libdataplus> |

`linux/rootfs-overlay-dp6/usr/bin/dp6cal` と `dp6touch` は手元でビルドした SH バイナリで、
このリポジトリには含めない。これらを配布物に含める場合は、GPL に従って対応ソースも
一緒に用意すること。

## ビルドにだけ使うもの（配布物には含めない）

| 名前 | 版 | ライセンス | 入手先 |
|---|---|---|---|
| Buildroot | 2026.08.2 | GPL-2.0-or-later（パッケージごとに別） | <https://buildroot.org> |
| devkitSH4 / elf2d01 | - | CASIO の SDK。**再配布しない** | 各自で入手 |
| libdataplus | master | 上流に明示的なライセンス表記なし | <https://github.com/brijohn/libdataplus> |

## libdataplus について

ローダは `libdataplus` を静的リンクしている。上流リポジトリには `COPYING` / `LICENSE` が無く、GitHub 上もライセンス未指定である。そのため、ローダの `.d01` を再配布できるかは上流の許諾に依存する。

- 確実に配布したい場合は、上流の作者に確認するか、`.d01` を同梱せず「自分でビルドする」形にする。
- 本リポジトリのソースだけでは `.d01` を作れない（libdataplus と devkitSH4 が要る）。

## 参考にしたプロジェクト

- [kuroma6666/exword-dp10-linux](https://github.com/kuroma6666/exword-dp10-linux)（DP10 向けの Linux 移植）
  - ビルドの流れ、Buildroot の使い方、DP10 のボード対応、ローダの構成を参考にした。
  - 本リポジトリの `linux/overlay` のうち DP10 のもの（`mach-dp10` など）は、このプロジェクト由来である。

## フォント

画面のフォントは本リポジトリのソースである。由来は `DEPENDENCIES.md` を参照。
