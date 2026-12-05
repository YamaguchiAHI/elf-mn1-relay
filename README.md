# MN1 Relay

Windows PC の Chrome などのブラウザで開いた WebXR のページを、ソニーの空間再現ディスプレイ ELF-MN1 に立体表示するための中継アプリです（Unity 製）。開発中のサイトを使い慣れたブラウザと DevTools で確認したり、普段のブラウザで ELF-MN1 向けのサイトを閲覧したりする場合に使います。

ELF-MN1 向けのサイトが読み込む `mn1xr.js`、サンプルサイト、サイトの作り方の解説、Android 端末と Windows PC で動作するブラウザアプリ MN1 Browser は、[elf-mn1-webxr-sample](https://github.com/YamaguchiAHI/elf-mn1-webxr-sample) で公開しています。`mn1xr.js` を読み込んだサイトは MN1 Browser と MN1 Relay のどちらでも立体表示できます。

> **非公式のサンプルです。** ソニーとは関係がなく、ソニーのサポート対象外です。
> ELF-MN1 への表示には、ソニーが公開している Spatial Reality Display Plugin for Unity を使用します。プラグインと ELF-MN1 のランタイムの利用条件（商用利用を含む）は、[ソニーの開発者サイト](https://xyn.sony.net/ja/developer/spatial-reality-display-mini)で確認してください。

<p>
<img src="docs/images/relay.png" width="270" alt="立体表示中の MN1 Relay のウィンドウ">
<img src="docs/images/relay_ask.png" width="270" alt="MN1 Relay が立体表示の許可を確認する画面">
</p>

*MN1 Relay のウィンドウです。左が立体表示中の状態、右がサイトに立体表示を許可するかどうかの確認画面です。*

## Chrome では立体表示できない理由

WebXR のページは、ブラウザが端末の XR ランタイム（VR ヘッドセットなどへの表示を受け持つソフトウェア）を通して描画します。ELF-MN1 の場合は、Android でも Windows でも、Chrome などのブラウザ組み込みの WebXR からは立体表示できません。

- Windows：ソニーの Spatial Reality Display Settings には OpenXR ランタイムが含まれていますが、Windows 版の Chrome と Edge は、ブラウザのサンドボックス（AppContainer）の中から使えることを示す拡張機能 `XR_EXT_win32_appcontainer_compatible` に対応した OpenXR ランタイムしか使いません。ソニーのランタイムはこの拡張機能に対応していないため、`navigator.xr.isSessionSupported('immersive-vr')` は `false` になり、立体表示を開始できません（Chrome 158 と Edge 158 で確認）。
- Android：ソニーが Android 向けに提供しているのは Unity 向けのプラグインだけで、ELF-MN1 用の XR ランタイムはありません。そのため、Android 端末の Chrome で WebXR のページを開いても、ELF-MN1 には表示されません。Android ではブラウザを組み込んだアプリ [MN1 Browser](https://github.com/YamaguchiAHI/elf-mn1-webxr-sample) を使います。

そこで MN1 Relay は、ブラウザ組み込みの WebXR を使わずに、ソニーのプラグインを使った Unity アプリが表示を受け持ちます。サイトが読み込んだ `mn1xr.js` が WebSocket で MN1 Relay に接続して WebXR API を提供し、MN1 Relay は視聴者の目の位置をページに送って、ページが描画した左右の目の画像をブラウザのウィンドウからキャプチャし、ELF-MN1 に表示します。そのため、ブラウザ自体が ELF-MN1 に対応している必要はなく、サイトは標準の WebXR API のまま ELF-MN1 に対応できます。

ELF-MN1 への表示には、ソニーが公開しているプラグインと Windows の公開 API だけを使用しており、SDK やランタイムの解析はしていません。

## 特長

- `mn1xr.js` を読み込んだサイトは、標準の WebXR API（`navigator.xr.requestSession('immersive-vr')`）で立体表示できます。three.js の `renderer.xr` もそのまま使えます。
- ブラウザ組み込みの WebXR はそのまま使えるため、同じページを VR ヘッドセットでも表示できます。MN1 Relay が起動していない間は、要求はブラウザ組み込みの WebXR に渡されます。
- 目の位置を送る前に、サイトごとに立体表示を許可するかどうかを確認します。確認せずに許可するサイトを登録することもできます。
- 立体表示していない間は、ブラウザのウィンドウをキャプチャせず、ELF-MN1 にも何も表示しません。

## 必要なもの

- ELF-MN1
- ELF-MN1 を接続でき、ソニーの Spatial Reality Display Settings をインストールした Windows 11 PC
- ブラウザ：Google Chrome で動作を確認しています。
- Microsoft Edge WebView2 ランタイム（MN1 Relay 自身のウィンドウの表示に使用します）
- アプリをビルドする場合：Unity 6000.3 と Spatial Reality Display Plugin for Unity 3.0.0。プラグインはこのリポジトリに含まれていないため、ソニーの開発者サイトから入手してください。ネイティブプラグイン `RelayWin.dll` を再ビルドする場合は、Visual Studio の「C++ によるデスクトップ開発」ワークロードも必要です。ビルド済みの DLL はリポジトリに含まれています。

## プロジェクトを開く

1. ソニーの開発者サイトから、Spatial Reality Display Plugin for Unity 3.0.0 の unitypackage を入手します。プラグインと ELF-MN1 のランタイムの利用条件も、開発者サイトで確認してください。
2. `UnityApp` フォルダを Unity Hub で開きます。最初はプラグインがないためコンパイルエラーになります。セーフモードで開くかを確認されたら「Ignore」を選びます。
3. 「Assets > Import Package > Custom Package...」から unitypackage をインポートします。プラグインは `Assets/SRDisplayUnityPlugin` に配置されます。

## ビルドする

メニューの「MN1 Relay > Build Windows」を選ぶと、`UnityApp/Build/Windows/MN1Relay.exe` が作成されます。シーン `Assets/Scenes/Main.unity` がない場合は、先に「MN1 Relay > Make scene」でシーンを作成してください。

コマンドラインからビルドする場合は、`UnityApp` フォルダで次のコマンドを実行します。環境変数 `MN1_DEV_BUILD=1` を設定すると開発ビルドになり、MN1 Relay のウィンドウで DevTools を使えます。

```
Unity.exe -batchmode -quit -projectPath . -buildTarget Win64 -executeMethod RelayBuild.BuildWindows -logFile build.log
```

WebSocket サーバーやキャプチャは C++ のネイティブプラグイン `Assets/Plugins/x86_64/RelayWin.dll` で実装しており、ソースコードは `Native/RelayWin/` にあります。ソースコードを変更した場合は、Unity エディターを閉じてから次のスクリプトで DLL を再ビルドします。初回実行時には、WebView2 SDK（NuGet パッケージ Microsoft.Web.WebView2）が nuget.org から `Native/RelayWin/packages/` にダウンロードされます。

```
powershell -ExecutionPolicy Bypass -File Native\RelayWin\build.ps1
```

## 使い方

1. ELF-MN1 を PC に接続してから `MN1Relay.exe` を起動します。メインディスプレイの右側に MN1 Relay のウィンドウが開き、ELF-MN1 の接続状態、接続中のページ、立体表示中のサイトが表示されます。
2. Chrome などのブラウザで ELF-MN1 向けのサイトを開き、ページの立体表示ボタンを押します。試すには、elf-mn1-webxr-sample の [サンプルサイト](https://github.com/YamaguchiAHI/elf-mn1-webxr-sample/tree/main/WebSamples) を使えます。
3. MN1 Relay のウィンドウが前面に表示され、そのサイトに目の位置を送ってよいかを確認されます。許可すると、ブラウザのウィンドウ内のキャンバスが ELF-MN1 に表示されます。

立体表示中は、ブラウザのウィンドウを最小化したり、ほかのウィンドウで隠したりしないでください。MN1 Relay のウィンドウを閉じると、アプリも終了します。

MN1 Relay は `127.0.0.1:48761` で接続を待ち受けます。ほかのアプリがこのポートを使用している場合は、起動時にエラーが表示されます。

起動時には、次のオプションを指定できます。

| オプション | 内容 |
|---|---|
| `-mn1-brightness <数値>` | 接続後、ELF-MN1 のバックライトの明るさをこの値に設定します（開発用）。 |
| `-relay-shots <フォルダ>` | 左右の目の画像（`left.png`、`right.png`）と、キャプチャしたキャンバスの画像（`picture.png`）を、2 秒ごとに指定したフォルダに保存します（開発用）。保存のたびに Unity の描画が止まるため、パフォーマンスを測定するときは指定しないでください。 |
| `-mn1-preview` | ソニーのプラグインが開くプレビューのウィンドウを、PC の画面に表示したままにします（開発用）。 |
| `-measure-lag` | 遅延を測定し、MN1 Relay のウィンドウとログに表示します（開発用）。測定中は、立体表示のキャンバスの左上の隅に、ページが番号を表す白黒の印を描きます。 |

## 解説

- [MN1 Relay の仕組み](docs/relay.md)：ページとの通信、ブラウザのウィンドウとキャンバスの検出、安全のための対策、制限事項
- [ELF-MN1 向けのサイトを作る](https://github.com/YamaguchiAHI/elf-mn1-webxr-sample/blob/main/docs/site-guide.md)（elf-mn1-webxr-sample）：座標系、`window.MN1`、対応している WebXR の機能、three.js での注意点

印刷や配布用の PDF 版もあります（[MN1 Relay の仕組み](docs/relay.pdf)）。

## 動作確認環境

| 項目 | 内容 |
|---|---|
| PC | Windows 11、GPU は AMD Radeon RX 6800S と内蔵 GPU（画面出力は内蔵 GPU）、表示スケール 200% |
| Spatial Reality Display Settings | 3.0.0 |
| Unity | 6000.3.27f1 |
| Spatial Reality Display Plugin for Unity | 3.0.0 |
| ブラウザ | Google Chrome 158 |

この環境で three.js のサンプルを Chrome で立体表示したときの測定値は、次のとおりです。

| 項目 | 測定値 |
|---|---|
| Unity の描画 | 毎秒 50〜61 フレーム |
| キャンバスの大きさ | 1118 × 1118 ピクセル（Chrome のウィンドウサイズによって変わる） |
| キャプチャした画像 | 毎秒 58〜61 枚（Unity の表示に使われたのは毎秒 40〜48 枚） |
| 遅延（`-measure-lag` で測定） | 約 6 フレーム |

ページは 60 fps で描画され、キャプチャもほぼ毎秒 60 枚届いています。Unity の描画は、ソニーのランタイムが合成を終えるのを待つ時間が 16 ms を超えることがあるため毎秒 60 フレームに届かず、表示に使われる画像は毎秒 40〜48 枚になります。

## 開発時の注意

- Windows では、Unity の `targetFrameRate` による 60 fps の制限が安定しません。そのため、`FramePacing.cs` で 1/60 秒ごとのタイミングに合わせてフレームを待機しています。
- ブラウザのウィンドウは Windows.Graphics.Capture でキャプチャしています。PC の画面がロックされている間は、Windows がウィンドウの画像をほとんど更新しないため、ELF-MN1 の表示もほとんど更新されません。
- PC にモニターが 2 台以上あると、ソニーのプラグインは ELF-MN1 のプレビューのウィンドウを PC のメインの画面に開き、非表示や最小化にしても開き直します。このアプリではプレビューに何も表示されないため、`OneWindow.cs` がこのウィンドウを小さくしてすべてのモニターの外に移動し、ELF-MN1 に表示する Unity のウィンドウとともにタスクバーと Alt+Tab から外しています。
- ソニーのプラグインは、接続されている ELF-MN1 の台数を 0.2 秒ごとに調べます。この処理はメインスレッドで動き、開発に使った PC では 1 回に数十 ms かかることがあるため、`SrdWatchOffMain.cs` がランタイムのプラグインを先にメインスレッドで読み込み、この処理をスレッドプールのスレッドから開始させています。
- ページとの通信の取り決めは、elf-mn1-webxr-sample の `mn1xr.js` と合わせて変更する必要があります。

## ライセンス

このリポジトリのコードと文書は [MIT License](LICENSE) で公開しています。

アプリは次のソフトウェアを使用しています。

| ソフトウェア | ライセンス |
|---|---|
| Spatial Reality Display Plugin for Unity（Sony Corporation） | BSD 3-Clause License（uHomography（MIT License）を含む）。このリポジトリには含まれていません。ELF-MN1 のランタイムには、ソニーの使用許諾契約が適用されます。 |
| WebView2 SDK（Microsoft） | BSD 3-Clause License と同等の Microsoft のライセンス |
