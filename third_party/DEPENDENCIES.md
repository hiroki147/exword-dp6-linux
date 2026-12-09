# 外部の依存

`linux/build.sh` が取得するもの。版・取得元・sha256 は `deps.lock` にあり、取得物は
リポジトリに入れず `$LX`(既定 `build/linux`)に置く。

| 名前 | 版 | 取得元 | ライセンス | 使い方 |
|---|---|---|---|---|
| Linux カーネル | 6.18.65 | <https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.65.tar.xz> | GPL-2.0-only(Linux-syscall-note つき) | `linux/patches` と `linux/overlay` を当ててビルドする |
| Buildroot | 2026.08.2 | <https://buildroot.org/downloads/buildroot-2026.08.2.tar.xz> | GPL-2.0-or-later(パッケージごとに別) | sh4aeb + musl の静的ツールチェーンと、BusyBox の initramfs(rootfs.cpio)を作る |

- Buildroot が作る rootfs の中身は、Buildroot の `legal-info` に従う。
  - 中身は BusyBox と musl。
- 画面のフォントとローダは本リポジトリのソースである。
