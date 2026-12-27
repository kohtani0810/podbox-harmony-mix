# PodBox Harmony Mix v4

PodBox のコミット `35bfb14c147091bdbdb2955150876e85ac1af135` を基にした iPod Video 第5・5.5世代向けの試験版です。オフラインで Harmonie の解析結果から類似曲を選びます。上流のビルド方法とライセンスは [README](README.md) を参照してください。

## 操作

- 曲一覧または再生画面で中央ボタンを長押しし、Instant Mix を選びます。同じ曲は再生位置を引き継ぎます。キュー切替時に短い音切れが生じる場合があります。
- 設定 → ライブラリ → Instant Mix の曲数で10～50曲を10曲刻みで指定します。初期値は開始曲を含めて20曲です。端末にある曲だけを選び、足りなければ選出済みの曲の候補をたどります。重複排除はDBの曲番号単位です。
- 設定 → サウンド設定 → デジタルブーストで OFF（初期値）、+3、+6、+9 dB を選べます。有効時は左右連動のピークリミッターが働きます。音量を下げてから設定してください。アナログ出力の上限は変わりません。

## データとビルド

別途生成した IMIXDB01 形式の類似曲DBを `/.rockbox/instantmix-a.db` に置きます。DBの絶対パスは端末上の音源パスと一致させてください。例は `/Music/アーティスト/アルバム/曲.m4a` です。個人の音源、解析DB、サーバー側の生成環境は同梱していません。

Rockbox 用 ARM ツールチェーンと PodBox のビルド依存関係を用意し、リポジトリ直下で実行します。

```sh
mkdir build-harmony
cd build-harmony
../tools/configure --appsdir=apps-ipod --target=ipodvideo --ram=64 --rbdir=/.rockbox --type=N
make -j4
make zip
sh ../tools/check-zip-langs.sh rockbox.zip
for item in theme help trim speech font games; do sh "../bundle-$item.sh" || exit 1; done
```

実機への導入前に既存データをバックアップしてください。電源断時の復旧は未保証です。シミュレーターの再生・復旧試験は [テスト手順](apps-ipod/playlist/tests/README.md) を参照してください。

音声処理の単体試験はリポジトリ直下から実行できます。

```sh
cc -O2 -Wall -Wextra -Werror -Iapps-ipod apps-ipod/playlist/tests/test_boost.c -lm -o /tmp/instantmix-test-boost
/tmp/instantmix-test-boost
```
