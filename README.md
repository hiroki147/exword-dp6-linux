# DP6 Linux

CASIO EX-word（DP6 / XD-D4800）で Linux を動かすためのカーネル、rootfs、ローダ。

- カーネル: Linux 6.18.65（ビッグエンディアン SH-4A、`mach-dp6`）
- カーネル内蔵の小さな initramfs（BusyBox + SD をマウントする init）だけを RAM に置く
- rootfs: SD カード上の ext4（`rootfs.ext2`、128MB）。RAM には展開しない
- 起動すると画面にコンソールが出て、BusyBox ash の `dp6#` プロンプトになる
- Xorg + twm + xterm（`dp6x` で起動）と、X を使わないフレームバッファ GUI `dp6gui` の両方が入る
- タッチは I2C 接続のパネルを evdev に流し、X では tslib、`dp6gui` では直接読む
- 音声は内蔵コーデック（AK464x 系）を I2C で初期化し、`/dev/dp6audio` へ 8kHz・ステレオの生 PCM を書いて鳴らす

> **注意**: 自己責任で使う。本体のファームウェアは書き換えない（ローダは SD の
> カーネルを読んで実行するだけ）が、起動後はローダに戻れない。電源キーか電池を抜いて
> 止める。動作確認した機種・ファームウェア以外では動かないことがある。

## 必要なもの

- CASIO EX-word DP6（XD-D4800）。確認したファームウェアの版は未記録
- SD カード（FAT。`rootfs.ext2` 用に 128MB 以上の空き）
- [libexword](https://github.com/brijohn/libexword) の `exword` / `dict` コマンド

## インストール

1. ローダを本体に入れる。

   ```sh
   sudo exword
   dict install KBOOT
   ```

   （`KBOOT/` をそのまま使う。中身は `dp6ldr.d01` とメタデータ。）

2. SD カードの**ルート**に次の 2 つを置く。

   - `dp6kern.bin` … カーネル（小さい initramfs 入り、約 4.7MB）
   - `rootfs.ext2` … SD rootfs イメージ（Buildroot が生成する 128MB の ext4）

   ローダは `\\crd0\dp6kern.bin` を読む。`rootfs.ext2` は Linux 側の
   initramfs が loop マウントする。

3. 本体のメニューから「DP6 Linux Loader」を起動する。
   - ヘッダとチェックサムを確認して、見つけた内容を画面に出す。
   - ENTER でカーネルを起動する。**戻れない。**
   - initramfs が SD を待ち、rootfs をマウントして `switch_root` する。
   - ブートログのあと `DP6 Linux (BusyBox init)` と出て `dp6#` になる。

   SD が見つからないときは initramfs のレスキューシェルに落ちる。
   `cat /proc/partitions` と `dmesg | tail -n 40` で SDHI の状態を確認できる。

## rootfs.ext2

`rootfs.ext2` は Buildroot が作る 128MB の ext4 イメージで、次のものが入る。

- BusyBox、musl libc
- Xorg、twm、xterm、X の fbdev / evdev / tslib ドライバ
- `/usr/bin/dp6gui`（X 無し GUI）と、`/usr/bin/dp6x`（X 起動スクリプト）
- `/usr/bin/dp6cal`、`/usr/bin/dp6touch`（タッチ校正・確認用の SH バイナリ）
- `/root/*.raw`（オーディオ確認用の合成 PCM。著作権物は含まない）
- `/etc/X11/xorg.conf`、`/etc/ts.conf`、`/etc/inittab`

**置き方は2通り。** initramfs は次の順に探す。

1. `mmcblk0p2` / `mmcblk1p2` を ext4 でマウント（SD を `p1=FAT / p2=ext4` に区切る）
2. FAT パーティションのルートにある `rootfs.ext2` を loop マウント
3. 同じ場所の `rootfs.sqfs` を squashfs で loop マウント

p2 に直接書く方が単純で速い。FAT のルートにイメージを置く方法は、カードの
レイアウトを変えずに `dp6kern.bin` と同じ場所へ置ける。

```sh
# p2 に直接書く（デバイス名は環境に合わせる）
sudo dd if=build/linux/out/rootfs.ext2 of=/dev/sdX2 bs=4M

# FAT のルートにファイルとして置く
cp build/linux/out/rootfs.ext2 /media/$USER/SDCARD/
```

中身を PC から編集するときは loop マウントする。

```sh
sudo mount -o loop,rw build/linux/out/rootfs.ext2 /mnt
# ... /mnt を編集 ...
sudo umount /mnt
```

rootfs は起動中も書き込み可能（`/etc/pointercal` など）。`/tmp` と `/dev` は
initramfs / devtmpfs 側で用意される。

## X（Xorg）

`dp6x` を実行すると Xorg が `:0`（vt2）で上がり、twm と xterm が起動する。
inittab は BusyBox のシェルだけを起動するので、X は自動では始まらない。

```sh
dp6x
```

- 画面: fbdev ドライバ（`/dev/fb0`）。パネルは `mach-dp6` のフレームバッファ
- ポインタ: tslib ドライバ。`/dev/input/event1` と `/etc/pointercal` を使う
- キーボード: evdev ドライバ（`/dev/input/event0`）
- ウィンドウマネージャ: twm。`~/.twmrc` が無ければ `system.twmrc` から作る
- ターミナル: xterm。フォントは `fixed`

`/etc/X11/xorg.conf` は次を前提にしている。

- `AutoAddDevices` / `AutoEnableDevices` を無効化（udev に頼らない）
- fbdev の `shadow` モジュールは読み込むが、X の描画はフレームバッファへ直接行う
- tslib の端末は `event1`、evdev のキーボードは `event0` 固定

起動に失敗したときは次のログを見る。

```sh
cat /tmp/Xorg.log
cat /tmp/xout.txt
cat /tmp/twm.txt
cat /tmp/xterm.txt
```

`dp6diag` は同じ X 起動を診断用に行い、`/tmp/diag.txt` と各ログを SD の
FAT パーティションへコピーする。

X の小さな描画が重い原因は、画面更新が毎回フレームバッファ全体の DMA に
なっていたこと。現在は変更行だけを送る（下の「画面更新と CPU 負荷」）。
全画面を描き直す操作は従来どおり全体転送になる。

## タッチ

タッチパネルは SH7724 の IIC0 に繋がった I2C のコントローラー（TSC2003 系、
スレーブアドレス `0x48`）として扱う。`mach-dp6` の
`linux/overlay/arch/sh/boards/mach-dp6/dp6_touch.c` が次を行う。

- ペン検出: `PORTR`（`0xa405013c`）bit5 を5回読み、すべて 0 なら接触
- 座標: `0xc4`（X）/ `0xd4`（Y）を送り、2バイト受信 `(hi<<8|lo)>>4` を読む
- 出力: evdev の `ABS_X` / `ABS_Y` / `BTN_TOUCH`
- アイドル時はペン線だけを見て、接触中だけ I2C を読む

生の値は 12bit で、校正はユーザー空間で行う。

```sh
# 4点をタッチして /etc/pointercal を作る（tslib の linear プラグインが読む）
dp6cal

# X での確認
cat /etc/pointercal
```

`dp6cal` と `dp6touch` はコンパイル済みの SH バイナリで、`rootfs-overlay-dp6`
から rootfs に入る。

ドライバの状態は sysfs で確認できる。

```sh
cat /sys/devices/platform/dp6-touch/raw     # x/y down ok/fail iic_err
cat /sys/devices/platform/dp6-touch/regs    # PJCR/PRCR/PORTR/IIC レジスタ
cat /sys/devices/platform/dp6-touch/i2c_test # 押さずに I2C を1往復
```

CPU 負荷と追従性はモジュールパラメータで調整できる。

| パラメータ | 既定 | 意味 |
|---|---:|---|
| `samples` | 3 | 1軸あたりの I2C 読み取り回数（3〜5） |
| `poll_ms` | 16 | 接触中のポーリング間隔 |
| `idle_ms` | 30 | アイドル時のペン検出間隔 |

精度を純正ファームウェア寄りに戻すときは `samples=5`, `poll_ms=12`,
`idle_ms=20` にする。

```sh
echo 5  > /sys/module/dp6_touch/parameters/samples
echo 12 > /sys/module/dp6_touch/parameters/poll_ms
echo 20 > /sys/module/dp6_touch/parameters/idle_ms
```

`raw` がタッチしても変わらない場合は、`regs` で `PORTR` の bit5、`PJCR` の
I2C ピン設定、`MSTPCR2` の I2C0 停止ビットを見る。

## オーディオ

`mach-dp6` の `dp6_audio.c` が、ファームウェア ROM の手順どおりに CPG・FSI
（SH7724 の `0xfe3c0000`）・コーデックを初期化する。コーデックは IIC0 の
スレーブ `0x24`（AK464x 系）で、タッチと同じ IIC0 を共有するため
`dp6_touch.c` 側のロックを使う。

```sh
cat /proc/dp6audio                  # レジスタ・FIFO・アンダーラン回数
cat /root/tone440.raw > /dev/dp6audio   # 8kHz S16_LE ステレオの 440Hz (5秒)
cat /root/stereo440-660.raw > /dev/dp6audio # 左440 / 右660
cat /root/sweep80-3500.raw > /dev/dp6audio  # 80Hz→3.5kHz スイープ
cat /proc/dp6audio                  # errors under/over が増えていないか
```

`/root` のテスト音源はビルド時に `tools/gen-test-pcm.py` が生成する（リポジトリに
バイナリは置かない）。自前の音声は 8kHz・S16_LE・ステレオの raw に変換してから書く。

```sh
sox input.ogg -c 2 -r 8000 -b 16 -e signed-integer -t raw out.raw
cat out.raw > /dev/dp6audio
```

書き込みは 256KiB のリングバッファに積むだけで即座に戻り、カーネルスレッドが
0.5〜1ms ごとに FSI FIFO を補充する。SD の読み込みが詰まっても音が途切れにくい。
データが尽きたら無音で埋めるので、最後のサンプルが繰り返されるノイズも出ない。

サンプリング周波数は `FCLKACR` で決まり、実測に合わせて既定値は `0x2e`
（約 8036Hz）にしてある。実行中に変更すると自動で再初期化される。

```sh
echo 0x2e > /sys/module/dp6_audio/parameters/fclkacr
echo "rate 0x2e" > /proc/dp6audio
```

音量は `volume_shift`（全 PCM の右シフト、既定 `1` = -6dB）で調整する。

```sh
echo 2 > /sys/module/dp6_audio/parameters/volume_shift  # -12dB
echo 0 > /sys/module/dp6_audio/parameters/volume_shift  # 元の音量
```

その他のモジュールパラメータは `hp`（ヘッドホン用の初期化表）、`gpio`、
`tone_amp`（`echo tone` の振幅）。

## 画面更新と CPU 負荷

パネルは自分の RAM を持ち、更新のたびにフレームバッファを DMA で送る。以前は X の
小さな描画でも 528×320×2 = 337,920 バイト全体を転送し、その完了を割り込みを止めた
ビジーループで待っていた。現在は**変更された行だけ**をパネルのウィンドウに転送し、
DMA を開始したら待たずに戻る。前の転送がまだ動いていれば、その回は送らずに印を
付け直し、次の機会にまとめて送る。

| 更新範囲 | 転送量 | 全体比 |
|---|---:|---:|
| 8 ピクセル行（1 文字行） | 8,448 B | 2.5% |
| 16 ピクセル行 | 16,896 B | 5% |
| 全画面 | 337,920 B | 100% |

キャッシュの書き戻しも同じ範囲だけになる。全画面を描き直すアプリ（ウィンドウの
全面移動など）は従来どおり全体転送になる。X の設定は変えていない。

転送量は DMA の転送数を「ピクセル数 ÷ 16」で数える（ファームウェア SDK と同じ）。
以前の部分転送はバイト数をそのまま使っていて 2 倍の量を送り、ウィンドウの外まで
書いて画面が崩れていた。

部分転送を切って常に全画面を送る場合は、カーネル引数に `dp6fb.partial=0` を付ける。

カーネルは `CONFIG_PREEMPT=y` と `CONFIG_NO_HZ_IDLE=y` にしてあり、X とタッチが
同時に動いても切り替わりやすく、アイドル中のタイマ割り込みも止まる。

## 起動時間

起動が遅い主な原因は、起動コンソールが 1 回の出力ごとにフレームバッファ全体を
パネルへ DMA 転送し、その完了を割り込みを止めて待っていたこと。現在はコンソールも
**その `write()` で触れた行だけ**を送る。1 メッセージあたりの転送量は最大で
全画面の 1/40 程度になる。

あわせて次を短くした。

- SD カードの検出待ちを 100ms 間隔にした（以前は 1 秒間隔＋固定 1 秒待ち）
- rootfs を p2 から直接マウントできれば、その場で起動する
- `dp6x` の X ソケット待ちを 100ms 間隔、twm 後の固定待ちを 0.5 秒にした
- rootfs は `noatime` でマウントする

rootfs は **FAT 上の `rootfs.ext2` を loop マウントするより、ext4 の p2 に
直接置く方が速い**。loop は vfat を経由するため、小さな読み込みが多く遅くなる。

起動メッセージ自体を減らしたい場合は、カーネル引数に `quiet` を足す。`KCMDLINE`
を指定すると既定値が置き換わるので、CPU 1/2 を維持するなら `dp6_iclk=2` も書く。

```sh
KCMDLINE="console=tty0 rdinit=/init dp6_iclk=2 quiet" bash linux/build.sh kimg
```

## CPU クロック

CPU クロックはファームウェアが CPG に設定した値をそのまま使う。カーネルは起動時に
FRQCRA / FRQCRB / PLLCR を読んで `dmesg` に出す（`dp6cpg:` 行）。ビット配置は SDK の
`libdataplus/src/cpu/sh4a/cpg.s` と同じで、FRQCRA の 23..20 が CPU の分周、29..24 が
PLL の逓倍。

ファームウェアの設定は 1/3 だが、このツリーの既定の `KCMDLINE` は `dp6_iclk=2` を
付けて CPU を 1/2 で起動する（実機で BogoMIPS 24.18 → 37.88 を確認）。バスと
ペリフェラルの分周は変えないので、SDRAM・SD・I2C のタイミングはファームウェアの
まま。発熱・消費電力・安定性は保証しない。FRQCRA は電源を切れば戻るので、起動しなく
なっても電池を抜けば元に戻る。

元の 1/3 に戻すときは `dp6_iclk=3` を渡す。

```sh
KCMDLINE="console=tty0 rdinit=/init dp6_iclk=3" bash linux/build.sh kimg
```

`dp6_iclk=<分周>` は CPU の分周だけを変える。バス・ペリフェラルは変えない。

`CONFIG_GENERIC_CALIBRATE_DELAY` を有効にしてあるので、`udelay` / `mdelay` は固定値
ではなくタイマで実測した値を使う。`/proc/cpuinfo` の BogoMIPS も実測になる。

## GUI（X 無し）

`/usr/bin/dp6gui` はフレームバッファに直接描く小さなウィンドウ環境です。

```sh
dp6gui
```

- タッチでウィンドウをドラッグ、ボタンをタップ、×で閉じる
- TAB/F6 でフォーカス、矢印で移動、ENTER でタップ、ESC/電源キーで終了
- ソースとホスト側の描画テストは [apps/gui/](apps/gui/)

## メモリ使用量

以前の構成は rootfs（約 27MB）を initramfs としてカーネルに埋め込んでいたため、
16MB RAM では展開できず、ローダの 6MB ステージ領域にも収まらなかった。
現在はカーネルに BusyBox と init だけを入れ、rootfs は SD に置く。
`dp6kern.bin` は約 4.7MB になり、ローダの制限内に収まる。

## 動かないとき

画面の最後の状態を写真に撮る。どこで止まったかで原因が分かる。

- `not a DP6KIMG1 image` … `dp6kern.bin` が違う（古い、または壊れている）
- `size mismatch` … ファイルが途中で切れている。コピーし直す
- `Put dp6kern.bin in the SD card root.` … 置き場所が違う
- `*** DP6 initramfs: SD rootfs not found ***` … カーネルは起動したが SD が見えない。
  - `cat /proc/partitions` に `mmcblk0` があるか
  - `dmesg | grep -iE "sdhi|mmc"` に `SDHI ready ... CD=1` が出ているか
    （DP6 では INFO1 のカード検出ビットが効かないため、既定で
    `force_cd=1` 相当。検出ビットに戻すときは `dp6_sdhi.force_cd=0`）
  - `rootfs.ext2` が FAT のルートにあるか（p2 運用なら p2 が ext4 か）
  - データバスは既定で 1-bit（ファームウェアと同じ）。4-bit を試すときは
    `dp6_sdhi.bus_width4=1`
- `dp6x` で X が上がらない … `/tmp/Xorg.log` と `/tmp/xout.txt` を見る。
  `event0` / `event1` の番号、`/dev/fb0`、`/etc/pointercal` を確認する。
- タッチがずれる … `dp6cal` で `/etc/pointercal` を作り直す。

## ビルド

PC（Ubuntu/Mint）で行う。詳しくは [BUILDING.txt](BUILDING.txt)。

```sh
# ツールチェーン + rootfs.ext2 + カーネル（初回は1時間前後）
bash linux/build.sh all
# -> build/linux/out/dp6kern.bin  (約 4.7MB)
# -> build/linux/out/rootfs.ext2   (128MB、SD に置く)
```

`all` は Buildroot で sh4aeb + musl のツールチェーンと rootfs を作り、
`linux/rootfs-dp6-post-build.sh` が `apps/gui` の `dp6gui` とオーディオ確認用の
合成 PCM（`tools/gen-test-pcm.py`）を rootfs に入れる。
その後、カーネルに BusyBox と init だけの initramfs を埋め込む。

`dp6kern.bin` を SD の FAT ルートに、`rootfs.ext2` を同じ FAT ルート
（または ext4 の p2）に置く。`bash linux/build.sh kernel` / `kimg` だけを
やり直すと、`rootfs.ext2` は既存のものを使い回す。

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
