# dp6play

X を使わないフレームバッファ直描きの動画プレイヤーです。DP6 の
`/dev/fb0`（528×320 / RGB565）に MJPEG を描き、音声は `/dev/dp6audio`
（8kHz・S16_LE・ステレオ）へ流します。

DP6 の CPU には H.264 などのデコーダも FPU も無いため、MP4 をそのまま
再生することはできません。PC で `tools/mkdp6v.py` を使って **DP6VID1**
形式（ベースライン JPEG の連続 + 8kHz PCM）に変換してから SD カードに入れます。

## 変換（PC）

`ffmpeg` / `ffprobe` を使います。

```sh
# 6fps・264x160 に変換（既定。DP6 側で 528x320 に 2 倍拡大）
python3 tools/mkdp6v.py movie.mp4 -o movie.dp6v

# 少し滑らかに / 軽くしたいとき
python3 tools/mkdp6v.py movie.mp4 -o movie.dp6v --fps 8 --size 352x208
python3 tools/mkdp6v.py movie.mp4 -o movie.dp6v --fps 10 --quality 9

# 一部だけ切り出す
python3 tools/mkdp6v.py movie.mp4 -o clip.dp6v --start 00:01:00 --duration 30
```

- `--fps` の既定は 6。8〜10 にすると滑らかになりますが、デコードが
  追いつかないフレームは自動的に間引かれます。
- `--size` の既定は 264×160。DP6（528×320 の画面）では整数 2 倍に拡大
  して描くため、JPEG のデコードは 528×320 の約 1/4 の計算量です。
  小さいサイズにするほど軽くなります。
- 以前の 528×320 で作ったファイルも、プレイヤーが自動で 1/2 デコード
  （264×160）して 2 倍に拡大します。`-s` を指定した場合はそちらが優先です。
- `--quality` は ffmpeg の `-q:v`（2〜31、小さいほど高画質・大容量）。既定は 7。
- 縦横比は保ったまま黒帯を付けて出力サイズに収めます。
- 音声は 8kHz・ステレオ・16bit にリサンプルされます（DP6 の音声出力に合わせる）。
- 音声の無い動画や `--no-audio` では無音を入れます。

出力は 2 秒のテスト動画で約 0.2MB 程度です。SD カードの読み出しを考えると
数分のクリップに分けるのがおすすめです。

## 再生（DP6）

```sh
dp6play movie.dp6v
dp6play -i movie.dp6v      # 情報だけ表示
dp6play -m movie.dp6v      # 音を出さない
dp6play -s 2 movie.dp6v    # JPEG を 1/2 サイズでデコードして拡大（軽い）
dp6play --stats movie.dp6v # 終了時に読み込み・デコード・表示の時間を表示
```

- 音声デバイスが無い場合（または `-m`）は無音で映像だけ再生します。
- 音声と映像は PCM を時計にして同期します。デコードが遅れて遅れが 1 フレームを
  超えると、その映像フレームは飛ばして音声に合わせます。
- 音声は 300ms 先まで `/dev/dp6audio` のリングに積んでからデコードに入ります。
- `-s` を省略すると、幅が 352 を超えるものは自動で 1/2・1/4…（2 の累乗）で
  デコードします（528×320 のファイルは 1/2＝264×160）。JPEG のデコードは
  libjpeg の `JDCT_IFAST`・色差の間引きなし補間で行い、デコーダを全フレームで
  使い回します。描画はフレームバッファの mmap へ直接行います。
- `--stats` は終了時に表示・スキップしたフレーム数と、読み込み・デコード・
  表示（`msync`）に掛かった合計時間を stderr に表示します。遅いときの切り分け用です。

### 操作

| キー | 動作 |
|---|---|
| `Space` / `P` / `Enter` | 一時停止・再開 |
| `q` / `ESC` / 電源キー | 終了 |
| 画面タップ | 一時停止・再開 |

一時停止中は下に `PAUSE  HH:MM:SS` を表示します。再開時は音声の先読み分だけ
映像を追い越しさせ、一時停止中に進んだ音声と同期し直します。

## ビルド

Buildroot の `libjpeg` パッケージ（`BR2_PACKAGE_JPEG=y`）が必要です。

```sh
bash linux/build.sh toolchain   # rootfs に libjpeg と dp6play が入る
```

個別にビルドする場合（ツールチェーンと libjpeg がビルド済みであること）:

```sh
make -C apps/play              # ./dp6play（sh4aeb/musl、libjpeg に動的リンク）
make -C apps/play host         # ./dp6play-host（PC 用、libjpeg-dev が必要）
make -C apps/play test         # test.dp6v の先頭フレームを work/play-frames/ に PPM 出力
```

## DP6VID1 形式

すべてリトルエンディアン。

ヘッダ 64 バイト:

| オフセット | サイズ | 内容 |
|---:|---:|---|
| 0 | 8 | `"DP6VID1\0"` |
| 8 | 4 | version = 1 |
| 12 | 4 | width（JPEG のデコード前サイズ） |
| 16 | 4 | height |
| 20 | 4 | fps_num |
| 24 | 4 | fps_den |
| 28 | 4 | audio_rate（8000） |
| 32 | 4 | audio_channels（2） |
| 36 | 4 | frame_count |
| 40 | 8 | video_offset（フレームサイズ表の位置） |
| 48 | 8 | audio_offset（PCM の位置） |
| 56 | 8 | audio_bytes（4 の倍数） |

`video_offset` に `frame_count` 個の `u32`（各 JPEG のバイト数）が並び、その直後から
JPEG データが順に続きます。音声は `audio_offset` から S16_LE・2ch の生 PCM です。
音声長は `frame_count / fps` 秒に一致させます。
