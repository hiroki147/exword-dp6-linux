DP6 オーディオ立ち上げパッチ (bring-up 版)

overlay/ を linux/overlay/ にそのまま上書きコピーしてください。
  新規:   overlay/arch/sh/boards/mach-dp6/dp6_audio.c
  変更:   dp6_touch.c (IIC0 の共有ロックと dp6_iic_write_reg を追加), dp6.h, Makefile
dp6-audio-existing-files.diff は、変更した既存3ファイルの差分(確認用)です。

実機での確認手順:
  cat /proc/dp6audio               # まず CPG のレジスタを確認(クロック停止中)
  echo tone > /proc/dp6audio       # 矩形波(250Hz を約 2000 周期 = 8 秒)。終了後は自動で停止する
  cat /proc/dp6audio               # 再生中/直後のレジスタ(FSI は up の間だけ読める)
  echo init > /proc/dp6audio       # 音を出さずに up のまま保つ (無音を補充し続ける)
  cat tone440.raw > /dev/dp6audio  # 8kHz S16_LE ステレオの 440Hz サイン波 (5 秒)
  cat sweep80-3500.raw > /dev/dp6audio     # 80Hz→3.5kHz のスイープ (10 秒)
  cat stereo440-660.raw > /dev/dp6audio    # 左 440Hz / 右 660Hz (チャンネル確認)
  cat /proc/dp6audio               # errors under/over が 0 のままか確認する

  テスト用の生 PCM は rootfs の /root にあります（自作の合成音のみ、著作権物は含みません）。
  まず tone440.raw で「きれいなサイン波」が鳴るかを見てください。

自前の音声を鳴らす場合:
  44.1kHz 等の素材は、そのまま流すと 8kHz の FSI では約 5.5 倍遅く低くなります。
  PC 側で 8kHz にリサンプルしてから raw (S16_LE ステレオ) にしてください。
    sox input.ogg -c 2 -r 8000 -b 16 -e signed-integer -t raw out.raw gain -3 rate -v
  cat /root/out.raw > /dev/dp6audio

書き込み経路 (ガビガビ対策):
  write() は 256KiB のリングバッファ (8kHz ステレオで約 32 秒) に積むだけで即座に戻り、
  カーネルスレッド "dp6audio" (SCHED_FIFO prio=1) が 0.5〜1ms ごとに FSI FIFO を満杯近くまで補充します。
  SD カードの読み込みが詰まっても FIFO が枯れないので、従来の同期 PIO 書き込みで
  起きていたアンダーラン (ガビガビ) を避けられます。データが途切れたときは FIFO の
  残りを無音で埋めるので、最後のサンプルが繰り返されて「プチッ」と鳴ることもありません。
  close 時はリングと FIFO を鳴らし切ってから停止します。
  /proc/dp6audio の "errors under/over" は FIFO のアンダーラン/オーバーラン回数です。
  再生中に増え続ける場合は、その値を添えて報告してください。

サンプリング周波数調整:
  実測で水晶 12MHz / PLL×30 相当のため、デフォルト FCLKACR=0x2e (DIV=46) で約 8036 Hz (442 Hz 基準) に合わせています。
  さらに合わせたい場合はランタイム変更可能です:
    echo 0x2e > /sys/module/dp6_audio/parameters/fclkacr   # 自動で再初期化
    echo "rate 0x2e" > /proc/dp6audio                       # proc からも可

音量調整:
  volume_shift パラメータで全 PCM を右シフトできます (デフォルト 1 = -6 dB):
    echo 2 > /sys/module/dp6_audio/parameters/volume_shift  # -12 dB
    echo 0 > /sys/module/dp6_audio/parameters/volume_shift  # 0 dB (元の音量)

モジュールパラメータ(カーネルのコマンドラインなら dp6_audio.hp=1 など):
  hp=1 ヘッドホン用の表 / gpio=0 電源ピンを触らない / fclkacr=0x... / volume_shift=... / tone_amp=...
