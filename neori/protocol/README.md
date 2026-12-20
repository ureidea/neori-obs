# NEORI-PCM 1

NEORI-PCM 1 © 2026 Ureidea · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)

この文書は出典とライセンスを示し、変更した場合はその旨を明記して、商用を含め共有・翻案できます。出典は neori for OBS のソースに含まれる `neori/protocol/README.md` です。文書に記載したプラグイン側の実装コードは GPL-2.0-or-later です。

単一のローカル子プロセス。時計は 48,000 Hz。時刻、音源 ID、URL、曲名、設定パスは渡さない。
標準エラーは診断専用。describe は name, version, protocols（整数配列）, sampleRate, blockSize, lookahead（サンプル）, effects（キーから最小・最大の配列への対応）を持つ JSON を出力し終了する。

`stream --protocol 1` は stdin を読む前に stdout へ ASCII で次の行を LF で終えて flush する。

    NEORI-PCM 1 48000 240 48000 2912 3860

順に識別子、版、周波数、ホップ、先読み上限、要求バイト数、応答バイト数。行不一致、無応答（5秒）、不正値や途中 EOF は失敗。バイナリはパディングなし、リトルエンディアン。読み書きの分割・連結を許容し、全二重で排圧を扱う。整数は符号なし32ビット。音声は正規化した有限 IEEE754 float32。各面240サンプル、交互配置なし。

- 要求は id, run, voice, music, flags, correction, harmony, width の順に整数8個、続けて mono mic, music L, music R。flags の bit0 は歌唱、bit1 はマイク許可（0のときは入力もゼロ）、bit2 は時刻基準の処理で必ず1、bit8–15 はエコー0〜100（標準35）。予約ビットは0。補正0〜100、ハモリ・響き0〜150、各標準100。簡易実装では加工量を無視できる。
- run はセッション番号。id は0から連続。run変更または不連続で未出力と内部状態を破棄。voice, music は各入力の世代。許可の変更時に増やし、音楽はモード切替時にも増やす。過去の反射や判定を新世代へ持ち越さない。既に受け取った過去区間の許可と応答番号はその区間のものを使う。伴奏停止中はゼロを送る。
- 200要求目に最初の応答。その後は1対1で古い順。要求 i の応答に使えるのは i+199 まで。id, run, voice, music を元の要求から複写し、処理時間 ms（有限 float32、0〜60000）、voice L, voice R, music L, music R の順。1応答ごとに flush。OBS 側が許可と世代を照合して加算する。配信停止、パイプ終了時は末尾を流さない。
- 最小例は32バイトの整数ヘッダー (i,1,1,1,8967,100,100,100) と2880バイトのゼロを i=0..203 で送る。応答は id 0..4 の5件。実装例は reference/main.cpp、境界試験は tests/protocol.cpp。ファイル処理の render は拡張機能であり、プラグインに不要。
