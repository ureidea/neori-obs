# neori for OBS 0.3.5

Copyright © 2026 Ureidea

## GPL-2.0-or-later

以下のプログラムとそのソース、関連するインターフェース定義、ビルド・導入スクリプト、テストに GNU General Public License 第 2 版またはそれ以降の版を適用します。

- OBS プラグイン `neori.dll`
- Chrome 連携用ネイティブホスト `neori-host.exe`
- 簡易音声処理エンジン `neori-reference.exe`

これらは自由ソフトウェアです。Free Software Foundation が公表した GNU General Public License 第 2 版またはご希望によりそれ以降の版の条件に従って再配布、改変できます。役に立つことを願って配布していますが、商品性や特定目的への適合性を含め、適用法令で許される限り無保証です。詳しくは同梱の `GPL-2.0.txt` を参照してください。

対応ソースは Windows 配布 ZIP 内の `neori-obs-source.zip` に収録しています。インストールせずに展開して、直下の `README.md` からビルド手順を確認できます。公式音声処理エンジンの利用条件は GPL 対象部分の権利を制限しません。

## 通信仕様書

`neori/protocol/README.md` は NEORI-PCM 1 © 2026 Ureidea、[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) です。プラグイン側の通信コードと簡易エンジンには上記の GPL が適用されます。

## 第三者ソフトウェア・別配布の構成要素

- OBS Studio / libobs / frontend API は OBS Project と各貢献者の著作物です。[OBS Studio](https://github.com/obsproject/obs-studio)
- Qt 6 Core / Gui / Widgets / Network は The Qt Company Ltd. と各貢献者の著作物です。[Qt のライセンス](https://doc.qt.io/qt-6/licensing.html)
- Windows では OBS が提供する DLL を動的に利用します。OBS 本体、Qt の DLL、開発用の SDK はこのインストーラーに含めません。
- インストーラーには NSIS のランタイムが含まれます。Copyright © 2003–2021 NSIS Contributors. [NSIS のライセンス](https://nsis.sourceforge.io/License)
- 公式音声エンジンは別の構成要素です。そこに同梱する Node.js および関連ライブラリの表示はエンジンの Node-LICENSE.txt を参照してください。エンジンに対する条件を GPL 部分に及ぼしません。
