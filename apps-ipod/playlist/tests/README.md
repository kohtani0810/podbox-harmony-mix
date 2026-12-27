# Instant Mix キューの回帰試験

PodBox ルートから実行する。ホスト試験では記録の破損、短い読み書き、再復元などを検証する。

```sh
sh apps-ipod/playlist/tests/test_instantmix_recovery.sh -fsanitize=address,undefined -fno-omit-frame-pointer -g -no-pie
```

Linux SIM 結合試験の引数は、このツリーで configure 済みの iPod Video SIM ビルドディレクトリと対応する SIM 用 wav.codec。GCC、GNU Make、GNU ld、SDL2、Python 3 を使う。ビルドには書き込むため、ほかのビルドと並行実行しないこと。

```sh
python3 apps-ipod/playlist/tests/run_instantmix_sim.py \
    build-sim-instantmix-wps \
    build-sim-instantmix-wps/simdisk/.rockbox/codecs/wav.codec
```

テストは現行の rockboxui をビルドし、同じオブジェクトにテスト用の関数をリンクする。各テストの simdisk は一時ディレクトリで作成し、無音 WAV とコーデックのコピーだけを使う。音声出力と画面は SDL の dummy ドライバーを使う。実機や共有 simdisk の音源は変更しない。

- instantmix_commit_sim.c で旧キューの保持、24 箇所の失敗（名前変更後に失敗を返す3件を含む）、17 箇所のプロセス終了、USB 要求、復旧中断、旧ログなしを確認する。回復記録の退役前は旧ログと旧 resume、退役後は新ログと新 resume が期待値。
- instantmix_playback_sim.c で世代と容量の変化、制御ファイル置換の失敗、FD の移管、2 曲の再生、別プロセスでの 2 曲目の再開を確認する。
- 全件成功時の最終行は `PASS WAV playback and resume in a new process`。物理メディアの電源断試験は含まない。
