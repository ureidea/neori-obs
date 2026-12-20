# neori for OBS 0.3.5

neori は、OBS Studio で雑談と歌唱を切り替えられる Windows x64 向けプラグインです。音声と映像をそろえて出力し、OBS のマイク・伴奏ミュートと音量操作をそのまま使えます。OBS Project 公式の製品ではありません。

このリポジトリでは、次の 3 つのプログラムをビルドできます。公式音声処理エンジンや Chrome 拡張がなくても、同梱の簡易エンジンと OBS の既存ソースで動作を確認できます。音程補正や自動ハモリを行う公式エンジンと Chrome 拡張は別の配布物です。

| ファイル | 機能 | 主なソース |
| --- | --- | --- |
| `neori.dll` | OBS ドック、入力選択、映像と音声の同期 | `neori/live/` |
| `neori-host.exe` | Chrome で指定したタブの伴奏を同じ PC の OBS へ転送 | `neori/plugin/` |
| `neori-reference.exe` | 外部エンジンの通信と遅延を確認する最小実装 | `neori/reference/main.cpp` |

## ライセンス

Copyright © 2026 Ureidea

- 3 プログラムのソース、通信を実装するコード、ビルド・導入用スクリプト、テストは GPL-2.0-or-later です。GPL 第 2 版の全文はルートの `COPYING`、適用範囲と第三者の表示は `neori/packaging/NOTICES.md` にあります。
- 通信仕様書 `neori/protocol/README.md` には [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) が適用されます。通信の実装例は `neori/protocol/frames.hpp` と `neori/reference/main.cpp` にあります。

## ビルドする前に

対象の版のソースを展開し、`neori` ディレクトリの親で次のコマンドを実行します。依存物の版と SHA-256 は `neori/packaging/dependencies.json` にあります。ビルド対象に `plugin` を指定すると、Node.js と公式音声処理エンジンは不要です。

## Windows x64

Visual Studio 2022 の x64 開発者 PowerShell で実行します。C++20、Windows SDK、CMake 3.22 以上、Python 3.10 以上、NSIS 3、tar、curl が必要です。

```powershell
./neori/packaging/windows.ps1 -Component plugin -MakeNSIS 'C:\Program Files (x86)\NSIS\makensis.exe'
```

出力先は `release/neori-win-x64` です。再実行時は `-Output` で新しい出力先を選びます。

## Ubuntu 24.04 amd64 から Windows 向けにビルド

Python 3.11 以上、curl、tar、apt-get、dpkg-deb を使います。初回はツール類と SDK を取得します。xwin のライセンス確認に従ってください。キャッシュは `NEORI_BUILD_CACHE` で指定できます。

```sh
python3 -B neori/packaging/weave.py --component plugin
```

出力先は `release/neori/0.3.5` です。両環境とも `dependencies.json` の SHA-256 で OBS と Qt の取得物を照合し、`neori-plugin-setup.exe` と `neori-obs-source.zip` を作成します。配布元の署名鍵は必要ありません。

## Linux での単独試験

C++20、CMake、pkg-config、Python 3、Qt 6 Core/Gui/Widgets/Network、libobs と frontend API 32.2.2 を用意します。

```sh
cmake -S neori -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## 動作確認

OBS と Chrome を閉じてプラグインを導入します。テスト用の OBS で出力を停止し、neori を無効にした状態でドックの「入力」からマイク、伴奏と「動作確認用の簡易エンジン」を明示選択します。基本出力、48 kHz ステレオ、トラック 1、NVENC H.264、AAC 160、1080p30、録画品質「配信と同じ」、MKV で確認できます。

簡易版では音程補正やハモリは付きません。再起動後には選択が解除されます。無効時は通常の OBS 音声が流れます。公式エンジンが見つからなくても簡易版には自動で切り替わりません。
