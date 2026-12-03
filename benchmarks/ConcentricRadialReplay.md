# 同心円・開始半径0のRadial求解再生

**製品には、一般解の正の根と丸め順を保つ専用解を採用した。** Noto 128pxの14,480入力の再生で、一般解は中央値195.6～197.9 µs、専用解は60.3～60.5 µsだった。基準先行・専用解先行とも短縮し、検査したparameterのビット列とRGBAは一致した。OFF API短縮量は `Unknown`。

再生時の基準は子マスク再利用版 `88d6e94163c000214c4f395520f4c3647aaa46bb`。隔離worktreeに計測用パッチを適用した。再生時点の基準の後に、親マスクmoveとRadial専用解を製品へ統合した。[診断パッチ](radial/solve-replay.patch) · [求解比較・タイマー](radial/SolveReplay.hpp)

## 採取と適用条件

Noto Color Emojiの `😀🌈🍎🚀` を32px・128pxでshaping済みraster。各サイズで対象のRadialは1 paint、中心は両方とも(630, 360)、半径は0→534、不透明3 stopのPADだった。coverageが非ゼロの全求解呼び出しについて、現行の逆変換後のfloat座標、optional parameter、現行 `sampleColorLine<true>` が返したRGBAを採取した。無解もレコードに含める。境界テストでは同じサンプラーを使い、既存の不透明Radialエンコーダーを通す。

条件はfloatの中心2成分の完全一致、`r0 == 0`、`r1 > 0`。epsilonで中心を丸める経路はない。条件外は一般解を呼ぶ。専用解はCPU側で既に計算済みの同じ逆変換後座標を受ける。

| 実描画入力 | px | paint数 | 求解入力 | 有効 | 無解 |
|---|---:|---:|---:|---:|---:|
| Noto・対象 | 32 | 1 | 945 | 945 | 0 |
| Noto・対象 | 128 | 1 | 14,480 | 14,480 | 0 |
| 追加のfixture派生・対象 | 32 | 9 | 3,249 | 3,249 | 0 |
| 追加のfixture派生・対象 | 128 | 9 | 49,950 | 49,950 | 0 |
| 既存fixture・条件外 | 32 | 15 | 5,649 | 4,869 | 780 |
| 既存fixture・条件外 | 128 | 15 | 85,524 | 73,743 | 11,781 |

既存fixtureの `JKmno` で非同心、非ゼロ開始半径、PAD／REPEAT／REFLECTと混合alphaを検査した。既存の `mno` を派生させ、中心を一致させて移動、37度回転、非等方scaleをそれぞれ適用した `qrs` を診断用フォントへ生成した。各サイズ、foreground RGB (231,79,24) のalpha 255／128／0で実行した。既存fixtureのファイルはリポジトリ上でそのまま使用した。

## 数値契約

2案とも、上表の実入力で有効性の不一致0、最終float parameterのビット不一致0、RGBA不一致0。対象実入力は計68,624件、条件外は計91,173件。無解では後続の色サンプルを呼ばず、結果の有無を比較した。

合成入力は、実際の中心とxy各方向の隣接float、中心0の座標で半径・stop位置・半径2倍の両隣を使用した。軸上と斜め方向を通し、各paintの実際のstopとextendで採色した。Notoは計118件（有効110、無解8）、fixture派生は計1,332件（有効1,260、無解72）。どちらの案も有効性・parameterビット・RGBAの不一致0。最大parameter差は0。試験した有限入力での結果で、全てのfloat入力への網羅検査ではない。

選んだ専用解は通常の丸め環境で、FreeType固定小数点からの開始半径0が正のゼロとなることを利用する。同心なら `g = 0`、`b = -0`、`a = -double(r1) * r1`。`q = point - c0` は従来どおりfloatで、`c = dot(q,q)` は積・和をdoubleで計算する。中心では `c == 0` から無解。中心以外では、安定二次式の正の根 `c / (0.5 * sqrt(0.0 - 4.0*a*c))` を算出して最後にfloatへ丸める。負の根、根の順位付け、半径の有効性チェック、一般式の退化分岐を省く。通常の有限FreeType座標・正の半径では正の根が有効で、負の根が無効になる。別の丸めモードや非有限値での挙動は未検証。

比較用の直接式 `sqrt(c) / double(r1)` も今回検査した入力では一致した。double演算の丸め位置が異なり、最終floatへの丸め一致を一般には示せていない。今回の再生差も小さく、演算順の一致を説明できる正の根の経路を製品候補にする。

## 求解の再生時間

Windows x64、Ryzen 5 3600、affinity mask 4、MSVC 19.52.37029.0 Release /O2、FreeType 2.14.3、HarfBuzz 14.2.1。各順2プロセス、各プロセスでウォームアップ3・測定41反復。1反復は対象paintの入力全件。各サイズ・プロセスのA/Bは同じ捕捉順で同じ確保済み出力配列にoptional parameterを書き込んだ。Bの条件判定とpaint単位の係数準備は計時内。配列確保、描画中の採取、採色、全件の出力照合は計時外。測定後ごとに無解とparameterのビット列を実入力の参照値に照合した。

| サイズ | 案 | 順序 | 一般解p50 µs、2プロセス | 専用解p50 µs、2プロセス |
|---|---|---|---|---|
| 32 | 正の根 | AB | 12.7／12.7 | 4.0／3.9 |
| 32 | 正の根 | BA | 12.7／12.6 | 3.9／3.9 |
| 128 | 正の根 | AB | 195.6／197.3 | 60.4／60.4 |
| 128 | 正の根 | BA | 195.9／197.9 | 60.5／60.3 |
| 32 | 直接式 | AB | 12.8／12.8 | 3.9／3.7 |
| 32 | 直接式 | BA | 12.7／12.8 | 3.9／4.0 |
| 128 | 直接式 | AB | 194.8／197.4 | 59.0／58.1 |
| 128 | 直接式 | BA | 197.1／198.7 | 59.7／60.0 |

Aは一般解、Bは当該専用解。正の根の128px再生ではペア内短縮の中央値は135.1～137.6 µs。反復値・両端の分布と数値比較の内訳を保存した。この時間は逆変換・coverage・採色・描画を含む実APIの短縮見込みには使わない。[比較・再生JSONL](baselines/concentric-radial-replay-windows-x64.jsonl.gz)

## 製品統合の回帰確認

製品はFreeTypeから受けた固定小数点の中心座標で完全一致を判定する。異なる中心がfloatへの変換後に同じ値になる場合も一般解を選ぶ。paint単位で求解関数を選び、共通の画素ループで従来の座標変換と採色、coverage、合成を行う。診断成果物はベンチマーク配下に収録した。

Windows ReleaseのプローブON／OFFで、`RadialParameter` と既存7件が各8件合格した。親マスクmoveまでを含む `ca93f78` との既存parityは35条件・105 API結果・364,934,692 Bで不一致0。さらに診断用フォントの `qrs`（移動・回転・非等方scale）で同じparityドライバの `--radial` のフォントと文字列を差し替え、一般解の `88d6e94` と比較した。追加12条件・36 API結果・101,159,756 Bで不一致0（連結SHA-256 `8e574223e0dd2879fd9cbb70b54426fea699ceab2a10d02f413ac88ca605b094`）。[公開APIの比較手順](parity/README.md)

## 再現

1. `git worktree add --detach build/radial-solve/src 88d6e94163c000214c4f395520f4c3647aaa46bb` で隔離する。worktree内で `git apply ../../../benchmarks/radial/solve-replay.patch` を実行し、このブランチの `benchmarks/radial/SolveReplay.hpp` をworktreeの同じ相対パスへコピーする。
2. リポジトリルートから、fontTools 4.69.1でworktree内の `tests/fixtures/make_colr_fixture.py` を実行する。 `build/radial-solve/solve-fixture.ttf` が生成される。SHA-256は `0e72ccb20f8fad28d93db38a79214432c4094f905c2dfc1c568453abe4cd080c`。Notoは `69f216a4ec672bb910d652678301ffe3094c44e5d03276e794ef793d936a1f1d`、既存colr.ttfは `29531ec8a38425d7f5acd7db7d137a36e4fe939b8eea5bd4d1394630f4e1cea8`。
3. [同じvcpkgとReleaseビルド設定](radial/README.md)で隔離worktreeの `DokuTextRasterBench` をビルドする。 `DOKU_TEXT_RASTER_PROBES=OFF` で、診断パッチの計時だけを使う。
4. リポジトリルートから `41 88d6e94163c000214c4f395520f4c3647aaa46bb "AMD Ryzen 5 3600 6-Core Processor" --solve-noto` と `--solve-fixture` を、それぞれ環境変数 `DOKU_RADIAL_REPLAY=check` で実行する。Noto実入力を出力するには、Notoのcheck実行時に `DOKU_RADIAL_CAPTURE` で新しいバイナリファイルを指定する。追記形式なので各採取に新しい出力先を使う。パックは1件17 Bのlittle-endian `<ffBf4B`（x, y, 有効フラグ, parameter, RGBA）。32pxの945件の後に128pxの14,480件を収録した。無解のparameter・RGBA欄は0。[実入力バイナリ](baselines/concentric-radial-noto-inputs.bin.gz)
5. 各 `radial_check` 配列の列は、入力数、有効、無解、有効性不一致、parameterビット不一致、RGBA不一致、最大parameter絶対差。検査を通った案を `--solve-noto` で再生し、環境変数を `stable-AB`、`direct-AB`、`stable-BA`、`direct-BA` の順、次に逆順に指定する。各 `radial_replay` の `ns` は一般解、専用解の順。p10／中央値／p90は41値を昇順に並べた添字4／20／36。
