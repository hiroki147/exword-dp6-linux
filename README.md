# DP6 Linux

CASIO EX-word（DP6 / XD-D4800）で Linux を動かすためのカーネル、rootfs、ローダ。

- カーネル: Linux 6.18.65（ビッグエンディアン SH-4A、`mach-dp6`）
- カーネル内蔵の小さな initramfs（BusyBox + SD をマウントする init）だけを RAM に置く
- rootfs: SD カード上の ext4（`rootfs.ext2`、128MB）。RAM には展開しない
- 起動すると画面にコンソールが出て、BusyBox ash の `dp6#` プロンプトになる（nano 入り）
- Xorg + twm + xterm（`dp6x` で起動）と、X を使わないフレームバッファ GUI `dp6gui` の両方が入る
- `dp6play` で MJPEG + 8kHz PCM の動画（`DP6VID1`）を音付きで再生できる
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

2. SD カードに次の 2 つを置く。方法は 2 通り。

   - `dp6kern.bin` … カーネル（小さい initramfs 入り、約 4.7MB）
   - `rootfs.ext2` … SD rootfs イメージ（Buildroot が生成する 128MB の ext4）

   **一番簡単な方法（リポジトリ不要）**: カードの FAT32 ルートに
   `dp6kern.bin` と `rootfs.ext2` を置くだけ。p2 が無いカード向けで、
   FAT 上のイメージを loop マウントするため少し遅い。

   **速くする方法（推奨）**: `rootfs.ext2` を ext4 の p2 に書く。
   p2 があるとそちらが優先されるので、FAT に `rootfs.ext2` を残しても
   古い p2 が起動する点に注意。リポジトリを clone した PC なら
   `tools/dp6sd.sh layout/rootfs` が使える。clone していない場合は
   手動で p2 を作って `dd` する（下の「ストレージ」を参照）。

   どちらの方法でも `dp6kern.bin` は FAT ルートに必要。ローダは
   `\\crd0\dp6kern.bin` を読む。`rootfs.ext2` は Linux 側の initramfs が
   loop マウントする。

3. 本体のメニューから「DP6 Linux Loader」を起動する。
   - ヘッダとチェックサムを確認して、見つけた内容を画面に出す。
   - ENTER でカーネルを起動する。**戻れない。**
   - initramfs が SD を待ち、rootfs をマウントして `switch_root` する。
   - 起動ログは画面に出さず、`DP6 Linux (BusyBox init)` と `dp6#` だけになる。

   SD が見つからないときは initramfs のレスキューシェルに落ちる。
   `cat /proc/partitions` と `dmesg | tail -n 40` で SDHI の状態を確認できる。

## ストレージ（SD カードと rootfs）

DP6 のストレージは SD カードだけ。カーネルは 16MB の RAM に rootfs を展開せず、
SD 上の rootfs を直接マウントする。ファームウェアや本体の内蔵ストレージは書き換えない。

### カード構成

推奨は **p1 = FAT32 / p2 = ext4** の 2 パーティション構成。

| 場所 | 形式 | サイズ | 内容 |
|---|---|---:|---|
| p1 | FAT32 (`DP6BOOT`) | 2GiB | `dp6kern.bin`、予備の `rootfs.ext2` |
| p2 | ext4 (`DP6ROOT`) | 残り全部 | 実際に起動する rootfs |

```text
SD カード
├─ p1 FAT32 2GiB
│   ├─ dp6kern.bin      ... ローダが読むカーネル
│   └─ rootfs.ext2      ... FAT+loop 用の予備イメージ
└─ p2 ext4 128MB+
    └─ /bin /etc /usr ... 起動する rootfs
```

`tools/dp6sd.sh layout` はこの構成を一括で作る。p1 の FAT はローダが
`\\crd0\dp6kern.bin` を読むために必要。p2 を ext4 にして直接マウントするのが
最も速く、FAT 上の `rootfs.ext2` を loop マウントする構成より起動と X が軽い。

### rootfs.ext2 の中身

`rootfs.ext2` は Buildroot が作る **128MB の ext4 イメージ**。容量を減らして
パッケージを削ることはしていない。

- BusyBox、musl libc、nano（ncurses 使用）
- Xorg、twm、xterm、X の fbdev / evdev / tslib ドライバ
- `/usr/bin/dp6gui`（X 無し GUI）、`/usr/bin/dp6x`（X 起動スクリプト）
- `/usr/bin/dp6play`（MJPEG + PCM 動画プレイヤー、libjpeg に動的リンク）
- `/usr/bin/dp6bootlog`（起動情報と SD 速度の記録）
- `/usr/bin/dp6savelogs`（ログを SD へ退避）、`/usr/bin/dp6clk`（SD クロック試験）
- `/usr/bin/dp6cal`、`/usr/bin/dp6touch`（タッチ校正・確認用の SH バイナリ）
- `/root/*.raw`（オーディオ確認用の合成 PCM。著作権物は含まない）
- `/etc/X11/xorg.conf`、`/etc/ts.conf`、`/etc/inittab`

### 起動時の rootfs 探索順

initramfs は次の順に探し、最初に見つかったものを使う。

1. **ext4/ext2 の専用パーティション**（`p2` → `p1` → `p3` → `p4` の順）
2. FAT パーティションのルートにある `rootfs.ext2` を loop マウント
3. 同じ場所の `rootfs.sqfs` を squashfs で loop マウント

専用パーティションに置く場合は `ext4 → SD` の 1 段で読める。FAT 上のイメージは
`ext4 → loop → FAT → SD` の二重構造になり、小さな読み込みが増えて遅くなる。
どちらの構成でも自動で認識するので、カードのレイアウトを変えたくない場合は
FAT のルートに `rootfs.ext2` を置けばよい。

### マウントとジャーナル

rootfs は `rw,noatime,commit=600,barrier=0,data=writeback` でマウントする。
ジャーナル付き ext4 では、電源を切ったあとのリプレイが起動直後のカードを
busy にし、X の読み込みが数十秒待たされることがあった。そのため DP6 の
rootfs は **ジャーナル無効（ext2 相当）** にしてある。

- `tools/dp6sd.sh nojournal /dev/sdX` … 既存の p2 のジャーナルを外す
- `linux/build.sh toolchain` … 新しい `rootfs.ext2` を作るとき自動で外す
- ジャーナル無しの ext4 は `commit=` などを拒否するため、initramfs は
  `rw,noatime` へフォールバックする

クラッシュ時の復旧性より、読み出し中心の rootfs を速く動かすための割り切り。
重要なファイルを rootfs に置く場合は注意する。

起動中のマウントは次のようになる。

```text
/            SD の p2 ext4（または loop の rootfs.ext2 / rootfs.sqfs）
/tmp         tmpfs 8MB   ... X のログ、ソケット、HOME
/run         tmpfs 2MB
/dev         devtmpfs
/dev/shm     tmpfs 4MB   ... Xorg の共有メモリ
```

### SD への書き込みとログ

このカードは書き込みが非常に遅く（実測で約 11KB/s）、一度書くと数十秒
busy になって読み出しが詰まる。X の起動中に SD へ書くと X 自身が待たされるため、
**起動中と X の動作中は SD にログを書かない**。

| ログ | 場所 | 内容 |
|---|---|---|
| 起動情報 | `/tmp/logs/boot.log` | cmdline、マウント、パーティション、dmesg |
| SD 速度 | `/tmp/logs/io.log` | 読み出し、ブロックサイズ、トレース、クロック |
| X の診断 | `/tmp/logs/dp6x.log`、`/tmp/logs/xfail.log` | X 起動待ち、失敗時の `/proc/<pid>/stack` |
| 起動 150 秒後 | `/tmp/logs/xdiag.txt` | ps、free、マウント、dmesg |
| X 本体 | `/tmp/Xorg.log`、`/tmp/xout.txt`、`/tmp/twm.txt`、`/tmp/xterm.txt` | Xorg / twm / xterm |

`/tmp` は tmpfs なので再起動すると消える。SD に残したいときだけ手動で退避する。

```sh
dp6savelogs        # /tmp/logs と X のログを /root/logs へコピー
cat /root/logs/boot.log
cat /root/logs/Xorg.log
rm -rf /root/logs  # 不要になったら消す
```

`dp6bootlog` は SD の読み取りテストのため一時的に `dp6_sdhi.trace` を有効にするが、
テスト直後に必ず 0 に戻す。起動ログは既定で画面に出さず（カーネル引数 `quiet`）、
`init` の進捗もカーネルリングバッファにだけ残す。

### カードを作る・更新する

まず、使う方法を選ぶ。

- **リポジトリを clone していない / リリースのファイルだけ使う**
  - FAT ルートに `dp6kern.bin` と `rootfs.ext2` を置く（p2 が無いカード）
  - または `sudo dd if=rootfs.ext2 of=/dev/sdX2 bs=4M` で p2 に書く
  - この場合は下の `tools/dp6sd.sh` は不要
- **リポジトリを clone してビルドしている**
  - `tools/dp6sd.sh` が使える（下記）
  - `scripts` / `kernel` / `rmlogs` は `build/linux/out...` の生成物を使う

```sh
# ここから下は「clone してビルドした PC」向け
# カードを丸ごと作り直す（p1=FAT32 2GiB, p2=ext4。中身は消える）
sudo tools/dp6sd.sh layout /dev/sdX

# rootfs を p2 に書き、p1 の dp6kern.bin と予備 rootfs.ext2 も更新
sudo tools/dp6sd.sh rootfs /dev/sdX

# p2 の dp6x / dp6bootlog / dp6savelogs / dp6clk / xorg.conf / tslib ドライバだけ差し替え
# （イメージ全体を dd しないので /etc/pointercal を残せる）
sudo tools/dp6sd.sh scripts /dev/sdX

# p1 の dp6kern.bin だけ差し替え
sudo tools/dp6sd.sh kernel /dev/sdX

# p2 のジャーナルを無効化（ext2 相当）
sudo tools/dp6sd.sh nojournal /dev/sdX

# p2 の /root/logs（dp6savelogs で退避したログ）を削除
sudo tools/dp6sd.sh rmlogs /dev/sdX
```

**更新方法の違いに注意。** `rootfs` は p2 をイメージで丸ごと置き換えるので、
`/etc/pointercal` と `/root/logs` も消える。校正済みのタッチを残したまま
カーネル・スクリプト・タッチドライバだけ更新するなら `scripts`、`kernel`、
`rmlogs` を使う。rootfs を入れ替えたあとは `dp6cal` で再校正する。

`scripts` / `kernel` / `rmlogs` は clone したリポジトリと、ビルド済みの
`build/linux/out...` が必要。clone していない人向けには、リリースに
`dp6-scripts-v0.5.0.tar.gz`（スクリプト + tslib ドライバ + xorg.conf）を
添付している。p2 をマウントして展開すれば、`/etc/pointercal` を残したまま
更新できる。

```sh
sudo mount /dev/sdX2 /mnt
sudo tar -C /mnt -xzf dp6-scripts-v0.5.0.tar.gz
sudo rm -rf /mnt/root/logs          # 不要なログも消す
sudo umount /mnt
```

デバイスは `/dev/sdX2` のようにパーティションで指定してもよい。ルートや
スワップに使われているディスクは拒否する。`layout` と `rootfs` は確認
プロンプトが出る（`FORCE=1` で省略）。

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
- ポインタ: tslib ドライバ。`/dev/input/event1` と `/etc/pointercal` を使う。
  カーネルは生の 12bit 値（0〜4095）を出し、tslib の `linear` が校正済みの
  画面座標（528×320）へ変換する。xf86-input-tslib はそのままでは valuator の
  範囲を evdev の raw 最大値にして X 側でもう一度画面へ拡縮してしまうため、
  `linux/buildroot-patches/xdriver_xf86-input-tslib/` のパッチで
  valuator の範囲を `/dev/fb0` の解像度に合わせている
- キーボード: evdev ドライバ（`/dev/input/event0`）
- ウィンドウマネージャ: twm。`~/.twmrc` が無ければ `system.twmrc` から作る
- ターミナル: xterm。フォントは `fixed`

`/etc/X11/xorg.conf` は次を前提にしている。

- `AutoAddDevices` / `AutoEnableDevices` を無効化（udev に頼らない）
- fbdev の `shadow` モジュールは読み込むが、X の描画はフレームバッファへ直接行う
- tslib の端末は `event1`、evdev のキーボードは `event0` 固定

ログはすべて tmpfs の `/tmp/logs/` に置き、起動中や X の動作中は SD に
一切書かない（カードが busy になると読み出しが止まって X が待つため）。
`/tmp` は tmpfs なので再起動すると消える。SD へ残したいときだけ
`dp6savelogs` を実行する。

```sh
cat /tmp/Xorg.log
cat /tmp/xout.txt
cat /tmp/twm.txt
cat /tmp/xterm.txt
cat /tmp/logs/xfail.log      # X が起動できなかったときの /proc/<pid>/stack など
cat /tmp/logs/xdiag.txt      # 起動 150 秒後の状態

# 必要なときだけ SD の /root/logs へ退避（書き込み後しばらくカードが遅くなる）
dp6savelogs
cat /root/logs/Xorg.log
cat /root/logs/xfail.log
```

不要になった SD の `/root/logs` は `sudo tools/dp6sd.sh rmlogs /dev/sdX`、
または DP6 上で `rm -rf /root/logs` で消せる。

`HOME` は `/tmp` にしてある。X や twm が `~/.Xauthority` などを書いても
SD の書き込み待ちで止まらないようにするため。

起動時の情報と SD の読み出し速度は `dp6bootlog` が `/tmp/logs/` に残す
（起動中は SD に書かない）。PC で見たいときは `dp6savelogs` で退避する。

```sh
cat /tmp/logs/boot.log
cat /tmp/logs/io.log
cat /root/logs/dmesg.log    # dp6savelogs 後
```

`dp6clk` は SD クロック分周 `0x00` を試す手動ツール。結果は
`/tmp/logs/clk.log` に残る。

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

生の値は 12bit（0〜4095）で、タッチパネルは液晶の外（ツールバー側）まで
貼られているため、校正はユーザー空間のアフィン変換で行う。`dp6cal` は
5点から最小二乗で `/etc/pointercal`（7整数、SCALE=65536）を作り、
`-t` で同じ式を直接フレームバッファに描いて確認できる。X は tslib の
`linear` プラグイン経由でその結果を使う。`xf86-input-tslib` 側の valuator
範囲は上記のパッチで画面解像度に合わせてあるので、校正結果がそのまま
ポインタ位置になる（二重に拡縮されない）。

```sh
# 5点をタッチして /etc/pointercal を作る（tslib の linear プラグインが読む）
dp6cal
# 同じ pointercal を画面に描いて確認
dp6cal -t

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

既定のカーネル引数には `quiet` を入れてあり、起動ログは画面に出さない。
SD のトレース (`dp6-sdhi: ...`) や init の進捗もコンソールへは出さず、必要な
情報は `/tmp/logs` と `dmesg` に残す。起動ログを見たいときは `KCMDLINE` で
`quiet` を外す（`KCMDLINE` を指定すると既定値が置き換わるので、CPU 1/2 を
維持するなら `dp6_iclk=2` も書く）。

```sh
KCMDLINE="console=tty0 rdinit=/init dp6_iclk=2" bash linux/build.sh kimg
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

## 動画（dp6play）

`/usr/bin/dp6play` はフレームバッファに直接描く MJPEG プレイヤーで、
`/dev/dp6audio` へ 8kHz・ステレオの PCM を流して音付きで再生します。
DP6 には H.264 デコーダも FPU も無いので MP4 を直接は再生できません。
PC で `tools/mkdp6v.py`（ffmpeg / ffprobe が必要）を使って **DP6VID1** 形式に
変換してから SD カードに入れます。

```sh
# PC で変換（264x160 で保存し、DP6 側で 2 倍に拡大。音声は 8kHz ステレオ）
python3 tools/mkdp6v.py movie.mp4 -o movie.dp6v
python3 tools/mkdp6v.py movie.mp4 -o clip.dp6v --start 00:01:00 --duration 30
# 軽くしたいとき: 小さいサイズ / 低fps / 高めの -q:v
python3 tools/mkdp6v.py movie.mp4 -o movie.dp6v --size 352x208 --fps 6 --quality 9

# DP6 で再生
dp6play movie.dp6v
dp6play -i movie.dp6v      # 情報だけ表示
dp6play -m movie.dp6v      # 無音で再生
dp6play --stats movie.dp6v # 終了時に読み込み・デコード・表示時間を表示
```

- 264x160 の JPEG を 528x320 へ 2 倍拡大して描く。以前の 528x320 ファイルも
  自動で 1/2 デコード（`-s 2` 相当）するので同じ速さで再生できる
- libjpeg は `JDCT_IFAST`・間引きなしの色差補間・デコーダ使い回し・
  フレームバッファへの直描きで負荷を下げている
- 操作: `Space` / `P` / `Enter` または画面タップで一時停止・再開、
  `q` / `ESC` / 電源キーで終了
- 音声デバイスが無いときは無音で映像だけ再生する
- 音声と映像は PCM を時計にして同期し、デコードが 1 フレーム以上遅れたら
  映像フレームを落として音声に合わせる
- 形式・オプションの詳細は [apps/play/](apps/play/)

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
  - データバスは既定で 4-bit（`dp6_sdhi.bus_width4=0` で 1-bit）。
  - SD クロックの分周は `/sys/module/dp6_sdhi/parameters/clkdiv` で実行中に
    変えられる（`echo 0x40 > ...`）。0x01 が常に最速とは限らないため、
    `dd if=/dev/mmcblk0p2 of=/dev/null bs=4k count=64` で測って選ぶ。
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
`linux/buildroot-patches/` のパッケージパッチ（xf86-input-tslib の valuator
範囲修正）を当て、`linux/rootfs-dp6-post-build.sh` が `apps/gui` の `dp6gui`、
`apps/play` の `dp6play`、オーディオ確認用の合成 PCM（`tools/gen-test-pcm.py`）を
rootfs に入れる。`dp6play` は Buildroot の `libjpeg`（`BR2_PACKAGE_JPEG=y`）に
動的リンクする。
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

Linux カーネル・BusyBox・musl・xf86-input-tslib のソースは、それぞれの上流と、
このリポジトリの `linux/overlay` / `linux/patches` / `linux/buildroot-patches` /
`third_party/deps.lock` から再現できる。
