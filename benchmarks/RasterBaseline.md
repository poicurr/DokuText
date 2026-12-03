# ラスタライズのベースライン

2026-12-03、Windows x64。実アプリで各APIが呼ばれる頻度は UNKNOWN のため、優先順位は今回の代表入力で1回の操作から取り除ける仕事と、その根拠の確かさで決めた。

## 優先順位

| 順位 | 実測した仕事 | 次に検討する変更 | 正しさの判定 |
| --- | --- | --- | --- |
| 1 | Noto Color Emoji 4字・128px の空アトラスで、直接 `TextSystem::prepareLine` は **6.438 ms・4描画**。正確な追加計画を作ってから同じprepareを呼ぶと **12.173 ms・4＋4描画**。格納はどちらも4件。 | `buildTextAtlasAppendPlan` の `renderCluster` で生成して破棄するRGBAを対象にする。寸法と描画可否を厳密に判定できる形式から、画素生成を省く余地を調べる。描画失敗を含め同等性を保証できない場合は実描画が必要。 | 同一入力の候補、色数、正確なRGBAバイト数、各budgetの境界、描画不能な候補の除外、plan前後のアトラスrevisionを照合。後続prepareの画素・bearing・advance・登録数を直接prepareと比較する。 |
| 2 | 低水準 `DokuText::prepareText`、fixture混在・128pxの空アトラスでは、新規ページを更新結果へコピーするのに **2.342 ms・8 MiB**、戻り値のsnapshotに **2.825 ms・8 MiB**。登録済みでもsnapshotだけで **2.510 ms・8 MiB**。 | 可変cache版 `buildDrawRun/buildDrawText` が内部で呼ぶ `ensureGlyphs` の新規ページ更新を軽量化する。この呼び出し元が使うのは更新の診断で、更新用ページ画素を破棄している。戻り値として所有権を渡す段落snapshotは別のコストとして扱う。 | 公開 `GlyphAtlasCache::ensureGlyphs` の新規ページ画素、段落snapshotの独立性、後続の追加・evict・compact後の既返却結果、描画位置、atlas rect、診断を比較。`ColrAtlasTest` と `AtlasCacheApiTest` を実行する。 |
| 3 | Noto 4字・128pxで `blendSolid` は **1.782 ms・47回・981,808画素**、`pushClipMask` のマスク積は **1.012 ms・48回・1,000,848画素**。同じ48枚の輪郭ビットマップの転記元は計170,523画素。 | `rasterizeGlyphMask` で既知の転記矩形を使い、クリップ積と単色描画の走査範囲を絞れるか調べる。転記面積は候補の根拠で、非ゼロ面積や削減率の実測値ではない。 | 入れ子のclip、変換、範囲外・空のmask、半透明レイヤー、参照グリフ、Composite、端のcoverageを現行RGBAと照合する。ClipBoxをレイヤー合成後に適用する順序も `ColrAtlasTest` で検証する。 |

これらは次段階の候補である。表の時間は現行コードの処理時間であり、改善後の短縮時間は UNKNOWN。重複描画・大きなページコピーを使わない呼び出し元で、COLRv1自体の高速化が目的なら3番が直接の対象になる。

## APIとキャッシュ

fixtureは通常文字G、COLRv0のA、COLRv1のB/H/J/L/T/Uを各1字とした。Lineは `GABHJLTU`、Textは `GABH\nJLTU`。以下は128px。API列の単位はmsで、プローブをコンパイルから除いたAバッチの **中央値［p10–p90］**。区間時間と実描画回数はプローブONのAバッチを使った。区間列もms。追加・uploadは登録数と返却されたページupload plan数を表す。

| API | 状態 | API中央値［p10–p90］ms | 実描画 回 / ms | ensure ms | snapshot ms | 追加 / upload |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| `TextSystem::prepareLine` | 初回 | 3.596［3.558–3.705］ | 8 / 1.995 | 1.076 | — | 8 / 2 |
| `TextSystem::prepareLine` | 空 | 3.464［3.353–3.886］ | 8 / 2.000 | 1.077 | — | 8 / 2 |
| `TextSystem::prepareLine` | 登録済み | 0.062［0.052–0.092］ | 0 / 0.000 | 0.001 | — | 0 / 0 |
| `DokuText::rasterizeLine` | shaping済み | 2.203［2.173–2.284］ | 8 / 1.933 | — | — | — / — |
| `TextSystem::buildTextAtlasAppendPlan（1行）` | 空 | 2.283［2.252–2.364］ | 8 / 1.961 | — | — | 0 / — |
| `TextSystem::prepareLine` | plan直後 | 3.431［3.278–3.577］ | 8 / 1.947 | 1.106 | — | 8 / 2 |
| `plan＋prepareLine` | 2段階合計 | 5.704［5.554–6.253］ | 16 / 3.916 | 1.106 | — | 8 / 2 |
| `DokuText::prepareLine` | 空 | 6.428［5.863–6.805］ | 8 / 1.929 | 3.301 | — | 8 / — |
| `DokuText::prepareLine` | 登録済み | 2.431［2.358–2.525］ | 8 / 1.995 | 0.000 | — | 0 / — |
| `TextSystem::prepareText` | 初回 | 3.566［3.463–3.779］ | 8 / 1.957 | 1.083 | — | 8 / 2 |
| `TextSystem::prepareText` | 空 | 3.351［3.284–3.655］ | 8 / 1.967 | 1.095 | — | 8 / 2 |
| `TextSystem::prepareText` | 登録済み | 0.080［0.062–0.112］ | 0 / 0.000 | 0.001 | — | 0 / 0 |
| `DokuText::rasterizeText` | shaping済み | 2.238［2.138–2.381］ | 8 / 1.962 | — | — | — / — |
| `TextSystem::buildTextAtlasAppendPlan（2行）` | 空 | 2.193［2.140–2.283］ | 8 / 1.938 | — | — | 0 / — |
| `TextSystem::prepareText` | plan直後 | 3.311［3.220–3.537］ | 8 / 1.931 | 1.147 | — | 8 / 2 |
| `plan＋prepareText` | 2段階合計 | 5.504［5.420–5.895］ | 16 / 3.874 | 1.147 | — | 8 / 2 |
| `DokuText::prepareText` | 空 | 9.283［8.896–9.874］ | 8 / 1.930 | 3.548 | 2.825 | 8 / — |
| `DokuText::prepareText` | 登録済み | 4.954［4.742–5.309］ | 8 / 2.019 | 0.001 | 2.510 | 0 / — |

- 初回は新規system、登録したフォントチェーン、新規アトラスの最初のprepare。fixture 128pxの初回Lineでは新規faceが1件で0.156 ms、これを含むshapeLineが0.209 msだった。ウォームの空アトラスではface生成が0件、shapeLineが0.034 msだった。Notoの初回はshapeLine全体にも時間がかかり、初回差分をface生成だけに帰属できない。
- 登録済みのTextSystem経路では、すべての入力・サイズで実描画、追加、ページupload planが0。fixtureのLineではアトラス8 hit、グリフキャッシュ参照0回だった。低水準の登録済みprepareは先にラスタライズし、その後の格納判定が8 hitとなる。呼び出し元が低水準の画素付き結果を必要とするかで、この再描画を省けるかが決まる。
- 反復入力 `LLLLLLLL` の空アトラスでは、TextSystemの参照は8 miss、そのうちpending再利用7、実描画1、追加1。shaping済みの `DokuText::rasterizeLine` はセッション内グリフキャッシュが1 miss・7 hitで、実描画1に対しクラスタ画像の準備とblitは各8回だった。2行に分けた `rasterizeText` も1つのRasterSessionを使う。次のAPI呼び出しは新しいセッションで始まる。
- planは未登録の一意な候補だけを描き、正確なRGBAバイト数を算出する。通常のplan→prepareには、この画像の受け渡しがない。表の「2段階合計」は各反復の2区間を足してから分位点を求めた。間に入るベンチの結果検証は含まない。

## 実描画の内訳

shaping済みの `DokuText::rasterizeLine` で比較した。FT列は、グリフ・レイヤー・境界用のload、輪郭render、ClipBox用のFreeType描画の合計。DokuText列は単色・gradient・合成・blit、マスクの準備・保存・積・転記、描画ターゲットの初期化、ビットマップ変換、ClipBoxのalpha更新等の計測区間である。ClipBox用のFT時間はDokuText側から差し引いた。百分率の分母はONの `renderSingleGlyph` 包含時間。残差にはpaintグラフ制御、パレット取得、その他のライブラリ呼び出し、計測負荷が入る。各区間の中央値から求めた概算である。クラスタ画像の初期化とblitは実描画の外側で、API総時間に含まれる。

| 入力 | px | API総時間 OFF ms | 実描画 回 / ms ON | FT ms / 割合 | DokuText ms / 割合 | 残差 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| fixture 混在 | 32 | 0.175 | 8 / 0.156 | 0.013 / 8.7% | 0.130 / 83.4% | 0.012 |
| fixture 混在 | 128 | 2.203 | 8 / 1.933 | 0.028 / 1.5% | 1.874 / 97.0% | 0.030 |
| fixture L×8 | 32 | 0.077 | 1 / 0.050 | 0.001 / 2.2% | 0.046 / 93.8% | 0.002 |
| fixture L×8 | 128 | 1.018 | 1 / 0.704 | 0.003 / 0.4% | 0.695 / 98.7% | 0.006 |
| Inter DokuText | 32 | 0.145 | 8 / 0.122 | 0.112 / 91.9% | 0.008 / 6.3% | 0.002 |
| Inter DokuText | 128 | 0.879 | 8 / 0.638 | 0.526 / 82.4% | 0.101 / 15.9% | 0.011 |
| Noto 😀🌈🍎🚀 | 32 | 0.696 | 4 / 0.681 | 0.182 / 26.7% | 0.379 / 55.6% | 0.121 |
| Noto 😀🌈🍎🚀 | 128 | 5.686 | 4 / 5.449 | 0.400 / 7.3% | 4.850 / 89.0% | 0.199 |

Noto・128pxの輪郭マスク48回では、FT loadが0.121 ms、FT renderが0.257 ms、全マスクの初期化が0.019 ms、転記が0.192 ms、クリップ保存が0.040 msだった。Radialの画素ループ1回は1.577 ms・19,040画素。fixtureのU（ClipBoxなし）の `graphBounds` は1回・0.0024 msで、この入力では優先度が低い。これらの入力から他のCOLRv1グラフの分布は推定できない。

単行rasterで遅かった上位3件は、どれもNotoの128pxだった。😀（gid 2340）が2.406 ms、🚀（gid 3720）が1.588 ms、🌈（gid 3368）が0.704 ms。fixtureではL（gid 12）が0.696 msで続いた。これはグリフ単体の描画時間で、クラスタ合成・アトラス処理を含まない。

### グラデーションの追加比較

同じfixtureの既存グリフを単独で描き、128px、77×77＝5,929画素、同一のClipBox条件で比較した。各グリフは1回のAPI呼び出しで1回だけ実描画される。時間は41回の中央値。

| グリフ | 主なコード上の違い | stop準備 | 画素ループ |
| --- | --- | ---: | ---: |
| H / P・Linear | 同じ軸。Hは黒白補間、Pは同じoffsetに2 stopを置く段差 | 各0.2 µs | 260.1 / 57.6 µs |
| J / K・Radial | Jは等半径で中心が移動、Kは同心で半径が減少。`solveRadialParameter` の有効解と補間対象が変わる | 各0.2 µs | 152.8 / 281.8 µs |
| L / O・Sweep | Lは一周を赤青補間、Oは角度幅0のPAD。どちらも角度を計算し、Oは端点色を選ぶ | 各0.2 µs | 675.2 / 163.4 µs |

HとLで中間色を生成する経路は、画素ごとにstopを選択して線形光で補間し、結果をstraight sRGBへ再エンコードする。非線形域のエンコードには `pow` がある。LとOの実測差は約512 µsあり、両方のコード経路に `atan2` がある。J/Kでは判別式、実根、有効半径を評価し、解がない画素では補間を省く。比較は分岐・補間・エンコード込みであり、`pow`、`sqrt`、`atan2` 単独の所要時間は UNKNOWN。逆行列はpaint単位で、sRGBのデコードは256要素LUTを参照する。

## 画像とアトラス

fixture混在・128pxの `TextSystem::prepareLine` で、空アトラスへの追加の包含時間は1.077 ms。内訳のうち、1024² RGBAページ2枚を初期化する時間は1.014 ms・8 MiB、8グリフをアトラスへ転記する時間は0.055 ms・158,936 Bだった。クラスタ画像8枚の初期化は0.070 ms・158,936 B、blitは0.194 ms・39,734画素。layout、draw run、submissionの画像ペイロードコピーはいずれも0 Bだった。

低水準の段落prepareでは、layoutの行配列・平坦化配列とdraw runの行配列・平坦化配列へそれぞれ158,936 Bをコピーする。新規ページ更新とsnapshotの各8 MiBはこれらとは別である。snapshotには全ページとエントリーが含まれ、表のsnapshotバイト数はページRGBAだけを数える。登録済みでも、snapshotは計測ONのAPI時間の約50%を占めた。snapshotを公開結果として必要とする既存の呼び出し元には、その独立した内容を維持する必要がある。

## 計測負荷と範囲

同一CPUの論理CPU 2（affinity mask 4）に固定し、単一スレッドのRelease実行を OFF-A → ON-A → ON-B → OFF-B の順で直列に行った。各条件41サンプル、ウォーム条件は事前に3反復。firstは各サンプルとも新規systemで、OSのファイルキャッシュを消去していない。計時はAPI呼び出し直前から結果の構築完了まで。結果の検査・破棄、サンプル集計、出力は区間外である。

| 128pxの例 | ON/OFFの中央値差・A | 実行順を逆にしたB |
| --- | ---: | ---: |
| fixture混在・rasterizeLine | +0.2% | +1.5% |
| Noto・rasterizeLine | +7.1% | +2.0% |
| Noto・初回prepareLine | +45.9% | +4.7% |

150ケースの比率の中央値はAで+1.7%、Bで+3.6%。ケース別にはAが−18.7～+45.9%、Bが−31.1～+53.9%とばらついた。総時間にはOFF値を採用し、ONは区間の順位・処理量の確認に使った。短い区間やバッチ間差から小さな改善率を判断するには精度が足りない。

Windows 11 x64、Ryzen 5 3600、MSVC 19.52.37029.0、`/O2 /Ob2 /DNDEBUG /MD /std:c++20`、FreeType 2.14.3、HarfBuzz 14.2.1。palette 0、foregroundColorは未指定、atlasは1024×1024、padding 1。全ケースでAPI設定、resolved font、出力クラスタ数、グリフID・画像寸法、診断を検査した。通常経路のrasterは各入力・サイズのウォームアップ中にRGBAと描画済みalphaも確認した。プローブONでは描画形式と新規face数も実行ごとに検証した。既存CTestはON/OFFとも **24/24 PASS**。画素比較、ClipBoxの境界・適用順、線形光での補間・合成、foregroundの識別、bearing・advanceを検査する `DokuTextTestColrAtlas` を含む。

埋込ビットマップの実描画は0件。可変軸・他palette/foregroundでの性能、別CPU・OS、実アプリのAPI使用頻度、GPU転送、実メモリ帯域、heap allocation回数は未測定。処理画素数はループ領域または転記元の面積で、要求バイト数は画像寸法・ベクター長から求めた論理量である。

## 再現と結果形式

基準は `e1d6ff079fca9de8f12128bec6c6e3e822956737`、計測ソースは `762280009a6642d1c52654d6d445bca57b6c8e05`。Windowsの例ではvcpkgのCMake toolchainを設定し、リポジトリのルートから実行する。ベンチの引数は奇数の反復数、実行ソースのcommit、CPU名。必須fixtureを欠く場合は失敗し、任意の実フォントを欠く場合は `not_run` を出力する。

```powershell
$toolchain = Join-Path $env:VCPKG_ROOT scripts/buildsystems/vcpkg.cmake
$cpuName = (Get-CimInstance Win32_Processor).Name.Trim()
$sourceRevision = (git rev-parse HEAD).Trim()
(Get-Process -Id $PID).ProcessorAffinity = [IntPtr]4
foreach ($mode in 'off', 'on') {
  cmake -S . -B "build/raster-$mode" -A x64 "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DDOKU_TEXT_BUILD_RASTER_BENCH=ON "-DDOKU_TEXT_RASTER_PROBES=$mode"
  cmake --build "build/raster-$mode" --config Release
  ctest --test-dir "build/raster-$mode" -C Release --output-on-failure
}
foreach ($batch in 'off-a', 'on-a', 'on-b', 'off-b') {
  $mode = $batch.Split('-')[0]
  & "./build/raster-$mode/Release/DokuTextRasterBench.exe" 41 $sourceRevision $cpuName > "build/$batch.jsonl"
}
```

[全150ケースと遅いグリフ上位10件（JSONL）](baselines/raster-windows-x64.jsonl)。先頭行に共通環境、フォントSHA-256、計測日時と終了コードを収録した。ケース行の4組の時間はns単位のp10・中央値・p90。並べ替えた41標本の0始まり添字4・20・36を使用した。末尾10行はshaping済みの単行rasterで得た、フォント・サイズ・グリフIDごとの実描画時間の中央値順。

- `stages_on_a` の配列は順に、呼び出し／イベント数、1 APIあたり累積時間の中央値ns、合計面積、論理バイト数、最大幅、最大高さ。幅と高さの最大値は個別の集計。時間のないカウンターもある。省略した区間の実行量は0。結果の `-1` はそのAPIに該当する返却値がないことを表す。
- `ShapeText` は `ShapeLine` を含み、shapeはface生成を含む。`RasterText` は `RasterLine` を含み、rasterは実描画とクラスタ合成を含む。`LayoutText` はraster完了後の結果構築で `LayoutLine` を含む。`DrawText` は `DrawLine` を含む。bytes列はそれぞれの地点で行ったコピー分だけを数える。
- `Ensure ⊃ Pack ⊃ PageInit / PageUpdateCopy / AtlasCopy`。`SingleGlyph` は個々のrenderer区間の親。`GraphBounds` はルートからの事前走査で `BoundsLoad` を含み、`ClipBoxMask` は `ClipBoxFT` を含む。`Paint` は実際の訪問数のみで、再帰paintやevaluateの包含時間を加算しない。既存の `ColrV1RenderStats` は集計に使っていない。
