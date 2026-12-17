# Aura Lily

[简体中文](README.md) | [English](README.en.md) | [日本語](README.ja.md)

> デスクの上で暮らすオープンソース音声コンパニオン。聞き、話し、状態を表示し、自分の一日を過ごします。

Aura Lily は Waveshare ESP32-S3-RLCD-4.2 向けに作られています。小さな画面にチャットを押し込んだだけのものではありません。音声会話、キャラクターの状態、シーン、日々のリズムを、セルフホストできる ESP32-S3 デバイスにまとめます。端末は録音、音声、表示、ローカル操作を担当し、手元のサーバーが音声処理、モデル呼び出し、任意の世界状態を担当します。

## プロジェクトの位置づけ

Aura Lily は、個人のセルフホストと ESP32-S3 ハードウェア向けの、独立したオープンソースのデスクトップ音声コンパニオンプロジェクトです。音声会話、キャラクターの状態、シーン、予定、設定可能なゲートウェイをリポジトリに含み、自分で管理する PC、NAS、サーバーで動かせます。ハードウェア、UI、キャラクターリソースの二次開発の基盤にもなります。

## デモ

プロモーション動画 1

https://github.com/user-attachments/assets/97038f7a-a477-40c2-a7de-cabaafbf24f7

プロモーション動画 2

https://github.com/user-attachments/assets/ee1e3867-b63f-47fb-a90f-763486a94bb2

## ハードウェアとクレジット

Aura Lily は Waveshare の [ESP32-S3-RLCD-4.2 開発ボード](https://docs.waveshare.net/ESP32-S3-RLCD-4.2/)をベースにしています。筐体は [黄木匠（Siagfried）](https://makerworld.com.cn/zh/@Siagfried) が制作しました。参考モデルは [4.2 インチ反射型ディスプレイ用筐体](https://makerworld.com.cn/zh/models/2726139-wei-xue-4-2cun-quan-fan-she-ping-kai-fa-ban-wai-ke#profileId-3216633)です。

<table>
  <tr>
    <td><img src="docs/media/hardware/waveshare-esp32-s3-rlcd-4.2.webp" width="220" alt="Waveshare ESP32-S3-RLCD-4.2"></td>
    <td><img src="docs/media/posters/aura-braun.jpg" width="155" alt="Aura Lily Braun palette"></td>
    <td><img src="docs/media/posters/aura-pixel-green.jpg" width="155" alt="Aura Lily natural green pixel palette"></td>
    <td><img src="docs/media/posters/aura-famicom.jpg" width="155" alt="Aura Lily Nintendo palette"></td>
    <td><img src="docs/media/posters/aura-macintosh.jpg" width="155" alt="Aura Lily Macintosh palette"></td>
  </tr>
  <tr>
    <td align="center">元の開発ボード</td>
    <td align="center">Braun</td>
    <td align="center">ナチュラルグリーン</td>
    <td align="center">ファミコン</td>
    <td align="center">Macintosh</td>
  </tr>
</table>

## ふつうの音声アシスタントとの違い

- **会話は状態とつながっています。** Aura には気分、体力、満腹度、ストレス、好感度、豆子があります。会話、食事、休息、買い物、予定の完了によって状態の一部が変化します。
- **一日は固定スクリプトではありません。** 世界レイヤーには起床・三食・就寝前の整理という 5 つの生活アンカーがあり、時刻、天気、気分、体力、満腹度、ストレス、好感度、所持金から 4〜8 個の動的な活動を作ります。
- **言語は一貫した経路です。** 中国語、英語、日本語で、UI、音声認識結果、返答、TTS 出力が現在の会話言語に合わせて動作します。
- **端末そのものが体験です。** 400 x 300 の反射型 1-bit 画面に、キャラクター、服装、シーン、字幕、状態、情報ボードを表示します。短いローカル案内音声のために、毎回 TTS を呼ぶ必要はありません。

## 含まれる機能

| 領域 | 内容 |
| --- | --- |
| 音声ターン | 端末録音、Opus アップリンク、ASR、ストリーミング応答、TTS 音声の返送。字幕は実際の音声再生に合わせて進みます。 |
| 連続会話 | サーバーが聞き取り継続を返すと、端末はローカル VAD を使い、約 2 秒の無音で次のターンを送信します。左キーまたは BOOT で終了できます。「また後で」「もう行くね」「バイバイ」のような締めの言葉には、別れのあいさつのあと待機画面に戻り、次の録音には入りません。 |
| 3 言語 | 中国語、英語、日本語の UI と音声経路。利用枠の案内もローカライズされます。 |
| 日常世界 | 任意で有効にできる状態、予定、世界レイヤー。食事、休息、外出、買い物の予定は実際の状態変化として精算されます。 |
| ローカル接続 | 実際の SSID 名を表示する 2 つの保存済み Wi-Fi スロットと手動切り替え。 |
| OTA | デュアルアプリ領域、アプリ/アセット OTA、SHA-256 検証、起動ロールバック。古い単一パーティション端末は最初の OTA 移行前に一度だけ有線で完全書き込みが必要です。 |
| セルフホスト | Hermes、会話モデル、ASR、TTS、会話枠、任意の Soul を設定するローカル管理 UI。ファームウェアには既定のサーバー接続先を含みません。 |
| 感情チェーン | 各返答はモデルの最初の反応から始まり、体力やストレスなどの状態と直前の気分の慣性で補正されます。結果は会話枠の表情と TTS の声色に反映されます。 |
| ワールド台帳 | 気分・体力・場所の変化を前後の値と理由つきで記録します。1 時間以上離れてから話しかけると、その間に何をしていたかを答えられます。 |
| 音声設定とバックグラウンド処理 | 17 種類の安全な音声デバイス操作（選曲・再生モード・音量・言語・スリープ時間・画面切り替え）に対応し端末から実行結果を返します。購入操作は誤課金防止のため端末ボタン限定です。天気はバックグラウンドで調べます。 |
| TF 音楽と Wi-Fi 転送 | ローカル音楽プレーヤー（MP3/WAV/M4A/AAC、曲リスト＆ピクセルアニメ）および画面 QR 対応の Game Boy 風 Wi-Fi ファイルマネージャーを搭載。 |
| Paper & Ink RLCD UI | 下部 5 項目 Dock、2 カード店舗ハブ、2×3 アイコン設定カード、ディープスリープ時間帯設定、作者 QR ページ、既定音量 35%。 |
| X-Ray 画面 | 自己ホストの読み取り専用画面。ライト/ダーク自動切替とシネマフルスクリーンに対応し、感情推論と当日の台帳を再生できます（下記参照）。 |
| サービス障害の明示 | モデルの空応答や API エラーは一度だけ自動で再試行します。それでも失敗した場合は、サービス側のエラーであることをはっきり伝え、言い換えるかサーバーログを確認するよう案内します。決まり文句で本人の返答のように装うことはありません。通常の返答は書き換えません。 |

## 構成

```text
ESP32-S3 device
  microphone / buttons / RLCD / speaker
            | WebSocket
            v
Aura Lily gateway
  ASR -> conversation model -> TTS
            |
            +-- optional Aura state and daily-world layer
```

Aura Lily は Docker を使わず、自分で管理できる PC、NAS、またはサーバー上のネイティブ Python プロセスとして動きます。モデルと音声プロバイダーは自分で選択・設定します。端末には LAN、Tailscale、または公開アドレスを設定し、`127.0.0.1` は使いません。

## クイックスタート

### 1. ローカルサービスを起動する

必要なものは Python 3.11+、動作する `hermes` CLI、OpenAI-compatible モデル API または別の Hermes provider です。ファームウェアのビルドには ESP-IDF 5.x が必要です。

```bash
./tools/install_native.sh
# .env を編集して Hermes/provider、ASR、TTS を設定します。
.venv/bin/python tools/run_native.py
```

別のターミナルで確認します。

```bash
curl -s http://127.0.0.1:8765/health
```

#### 管理画面を開く

最初に設定例をコピーし、管理者パスワードを設定します。

```bash
cp .env.example .env
# .env を編集し、少なくとも以下を設定します。
# AURA_LILY_ADMIN_USER=admin
# AURA_LILY_ADMIN_PASSWORD=strong-password-here
```

次にサービスを起動します。

```bash
.venv/bin/python tools/run_native.py
```

同じホストでは `http://127.0.0.1:8765/admin` を開きます。LAN またはインターネットからは `http://<host-or-ip>:8765/admin` を使います。ログイン名は `AURA_LILY_ADMIN_USER`、パスワードは `AURA_LILY_ADMIN_PASSWORD` です。`8787` は端末用 WebSocket ゲートウェイ専用であり、管理画面ではありません。

管理画面をインターネットに公開する前に、HTTPS リバースプロキシを設定し、アクセス元 IP を制限してください。パスワードなしで管理ポートを公開しないでください。モデル認証情報はローカル実行環境にのみ保存され、このリポジトリからは提供されません。

### 2. 任意の世界レイヤーを有効にする

基本の Hermes ブリッジは単独で動作します。Aura の状態、シーン、予定を有効にするには `.env` に次を設定します。

```bash
AURA_PERSONA_ENABLED=1
```

Soul は空の状態で始まります。ローカル管理 UI から自分で入力するか、`.aura/persona/persona/soul.md` を作成してください。状態と予定は Git で無視される `.aura/` ローカル実行ディレクトリに保存されます。

### 3. X-Ray 画面を開く（任意）

X-Ray はあなた自身のサービス上で動く読み取り専用の画面です。いま考えていること、いる部屋、今日の気分曲線とワールド台帳を表示し、各ターンの最初の反応から最終的な気分までを再生できます。ワールドレイヤー（`AURA_PERSONA_ENABLED=1`）が必要で、ローカルの `.aura/` データだけを読み、プロジェクト側のサーバーには接続しません。

`.env` に十分に長いランダムなトークンを設定します。

```bash
AURA_TRACE_TOKEN=ランダムな文字列に置き換えてください
```

サービスを再起動し、`http://<host-or-ip>:8765/trace?token=<トークン>` を開きます。トークン未設定時は 404、誤ったトークンでは 403 を返します。

画面を公開したい場合（自分の紹介ページに埋め込むなど）は `AURA_TRACE_PUBLIC=1` も設定すると、`/trace/live` はトークンなしで開けます。**このアドレスにアクセスできる人は誰でも会話内容と状態を見られます。** 意図して公開する場合だけ有効にしてください。

### 4. 端末をビルドして書き込む

リポジトリにはファームウェアのソースコードと端末用アセットがすべて含まれています。通常は [Releases](https://github.com/norsizu/aura-lily/releases) から、ビルド済みの Web 書き込み用イメージをダウンロードしてください。開発者は次のコマンドで自分でビルドできます。Web 書き込み用イメージは Waveshare ESP32-S3-RLCD-4.2 向けです。最初の有線書き込みではファームウェア領域が置き換わるため、完了後にもう一度プロビジョニングしてください。

```bash
cd firmware/esp32
source "$HOME/esp/esp-idf/export.sh"
idf.py set-target esp32s3
idf.py menuconfig
idf.py build
idf.py -p /dev/cu.usbmodemXXXX flash monitor
```

各 Release に Web 書き込み用イメージと SHA-256 チェックサムを用意します。ファームウェアは既定ではプロジェクトのサーバーへ接続しません。初回プロビジョニング画面で自分の WebSocket アドレスを入力してください。

#### 通常のユーザー：ESP LaunchPad で書き込む

最初の書き込みに ESP-IDF をインストールする必要はありません。

1. Chrome または Edge と USB データケーブルを用意し、[最新 Release の完全な `.bin` イメージ](https://github.com/norsizu/aura-lily/releases/latest)をダウンロードします。
2. [Espressif ESP LaunchPad](https://espressif.github.io/esp-launchpad/)を開き、上部の **Connect** を押して、端末の USB シリアルポートを選択し、接続を許可します。
3. **DIY** を開き、Flash Address を `0x0000` に変更して、ダウンロードした完全な `.bin` を選択します。
4. **Program** を押して完了まで待ちます。Console タブからリセットするか、USB を一度抜き差しします。

これは 1 つの完全な結合イメージなので、ファイルは 1 つだけ追加します。LaunchPad の初期値 `0x1000` は使わず、`0x0000` にしてください。初回起動後は、自分の WebSocket アドレスを入力して再設定します。

`menuconfig > Aura Lily` で自分の WebSocket と OTA マニフェスト URL を設定するか、初回起動時のプロビジョニング画面から保存します。`127.0.0.1` ではなく、LAN、Tailscale、または公開アドレスを使ってください。

### 5. Wi-Fi と OTA

接続に成功した Wi-Fi は 2 件まで保存され、端末メニューで SSID が表示されます。既定の OTA サーバーはありません。`menuconfig > Aura Lily` に自分の HTTPS マニフェスト URL を設定し、`tools/make_ota_release.py` でファームウェアとアセットのマニフェストを作成してください。`manifest.json` を公開する前に、すべての成果物を先にアップロードします。

Hermes ブリッジの HTTP 契約とスモークテストの詳細は [Hermes bridge guide](integrations/hermes_lily_cli/README.md) を参照してください。

## リポジトリ構成

```text
firmware/esp32/                     ESP32-S3 firmware, display, audio and local assets
integrations/hermes_lily_cli/       Hermes bridge, HTTP/WS gateway and local admin UI
integrations/aura_persona_gateway/  Optional Aura state, reminders, weather and world schedule
tests/                              Focused gateway, world, Wi-Fi, OTA and quota tests
tools/                              Asset, voice, diagnostics and OTA release tools
```

## 設定の安全性

このリポジトリにはモデルのキー、既定のサービス接続先、個人のキャラクター設定は含まれていません。`.env`、`.aura/`、端末バックアップ、ビルド成果物は自分のプライベート環境で管理してください。

## 検証

```bash
python3 -m pytest -q tests
```

ファームウェアを公開する前には `idf.py build` も実行し、アプリケーションイメージが `0x280000` の OTA パーティションに収まることを確認してください。

## コミュニティ

[LINUX DO](https://linux.do/) へのオープンソース推進・コミュニティリンク。

ハードウェア移植、導入、キャラクターアセット、セルフホスト運用についての交流は「闲话 AI | Aura」QQ グループへ。グループ番号は `951895791` です。

<p align="center">
  <img src="docs/community/qq-group.jpg" width="250" alt="Xianhua AI Aura QQ group 951895791">
</p>
