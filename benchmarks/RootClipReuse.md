# 最上位のCOLRv1グリフclipで子マスクを再利用した場合の評価

**採用保留。** Noto 4字・128pxでは1回のrasterで48回のcombined生成、1,000,848 Bの初期化、170,523画素の積を省けた。公開出力は一致した。プローブOFFの実APIは、版順の反転と同版対照を含めると短縮を確定できなかった。以下はWindows x64の1台での結果。

基準Aは `7c3ef90599067e4107fe788c262af08c3775c9ba`、候補Bは `88d6e94163c000214c4f395520f4c3647aaa46bb`。[候補差分](https://github.com/poicurr/DokuText/compare/7c3ef90599067e4107fe788c262af08c3775c9ba...88d6e94163c000214c4f395520f4c3647aaa46bb)

## 適用条件と所有権

描画開始時にcurrentを全面255・全域boundsで初期化する。currentを更新するのはpushとpopだけで、popは保存していたマスクを戻す。push前にstackが空なら親はこの初期マスクで、全coverage値 `c` に対して `(255*c+127)/255 == c`（整数除算）が成立する。子を作る段階でbounds外は実際にゼロなので、空boundsの子も全面ゼロのバッファごと採用できる。

`pushClipMask(AlphaMask &&)` の唯一の呼出元が `rasterizeGlyphMask()` の戻り値を直接渡す。一時オブジェクトは参照に束縛され、最上位では `m_clipMask = std::move(mask)` が子のvectorとメタデータを引き継ぐ。入れ子では引数から読み、通常のcombinedを作る。親の保存はどちらも元の `m_clipStack.push_back(m_clipMask)`、復元も従来のmove。空clip下の子paintの訪問、失敗時の診断、最上位ClipBoxの合成後適用は共通の経路を通る。

## 描画を維持した基準版での分離計測

診断ONはpush前のstackで分類する。表の時間はshaping済み `DokuText::rasterizeLine` 1回当たりの区間合計を41回測ったp10／中央値／p90（µs）。「生成」はcombinedバッファの確保を必要とする場合の費用と全面ゼロ初期化、「積」は交差内のcoverageループ。空交差はboundsの端点で数えた。通常ONのClipMultiplyは生成、積、currentへの移動等を含む親区間で、診断ONとは別プロセスで測った。

| 入力 | px | 階層 | push | 全面初期化B | 積画素 | 空交差 | 生成 µs | 積 µs |
|---|---:|---|---:|---:|---:|---:|---|---|
| Noto | 32 | 最上位 | 48 | 62,553 | 11,468 | 0 | 3.4/3.7/4.3 | 15.1/15.7/17.0 |
| Noto | 128 | 最上位 | 48 | 1,000,848 | 170,523 | 0 | 15.3/25.8/42.4 | 207.1/224.2/300.5 |
| fixture混在 | 32 | 最上位 | 3 | 1,200 | 390 | 0 | 0.1/0.2/0.3 | 0.5/0.6/0.6 |
| fixture混在 | 128 | 最上位 | 3 | 17,787 | 6,188 | 0 | 0.3/0.5/0.7 | 7.3/8.1/11.3 |
| clip.ttf の AF | 32 | 最上位 | 2 | 800 | 130 | 1 | 0.2/0.3/0.3 | 0.2/0.2/0.3 |
| 同 | 32 | 入れ子 | 1 | 400 | 30 | 0 | 0.1/0.1/0.2 | 0.0/0.1/0.1 |
| 同 | 128 | 最上位 | 2 | 11,858 | 2,080 | 1 | 1.5/1.6/1.8 | 2.6/2.7/2.8 |
| 同 | 128 | 入れ子 | 1 | 5,929 | 520 | 0 | 0.1/0.2/0.2 | 0.7/0.8/0.8 |

Notoとfixture混在の入れ子は0回。反復L・Interは両サイズとも両階層0回、0 B、0画素。AFは指定4入力で観測できなかった入れ子と最上位空交差を含む補足入力。論理Bから実メモリ帯域やheapの割当回数は求めていない。

## 通常ONでの仕事量の変化

通常150条件とAFの4条件（2サイズ×raster・空アトラスprepareLine）で、基準のClipMultiply件数＝最上位再利用＋入れ子合成、基準の初期化B・積画素＝事前計測の最上位＋入れ子、候補の初期化B・積画素＝入れ子を確認した。AF・128pxの候補は再利用2回、通常合成1回・5,929 B・520画素。通常合成を残すべき場合の照合にも実描画を用いた。

Noto 128pxの通常ONは基準のClipMultiplyが48回・232.1 µs（221.9–247.9）、候補はClipMultiply 0回、ClipChildReuseが48回・8.8 µs（6.5–10.3）。単位は中央値（p10–p90）。ClipChildReuseは所有権の引き継ぎを囲む。親を保存するClipSaveは別区間。数字は実APIの短縮予測には用いない。

子のMaskInitは48回・1,000,848 B、MaskCopyは48回・170,523 B。MaskLoad／MaskRender各48回、実グリフ描画4回、paint訪問102回、親保存48回・1,000,848 B、親復元48回、直接prepareの追加4件を維持した。復元回数は基準の診断ONと候補の通常ONで照合した。その他の既存stageも呼出し数・画素・論理B・最大寸法が一致。登録済み・計画後の高水準prepareは実描画0、低水準更新用ページコピーは0 Bだった。

## 公開APIと回帰テスト

同じドライバ・同じフォントでグリフと全ページRGBA、寸法、bearing、advance、配置、entry、UV、material、診断・revisionを比較。更新entry、upload plan、missing glyphは記録対象の件数を比較した。[記録形式](parity/README.md)

| 比較セット | 条件 | API結果 | 比較B | 不一致B |
|---|---:|---:|---:|---:|
| existing | 16 | 48 | 188,052,994 | 0 |
| radial | 12 | 36 | 101,157,479 | 0 |
| clusters | 4 | 12 | 50,438,916 | 0 |
| solid | 3 | 9 | 25,285,303 | 0 |
| 合計 | 35 | 105 | 364,934,692 | 0 |

Windows Releaseの通常ON・OFFで、ColrAtlas、GlyphMaskCopy、SingleGlyphCluster、OpaqueRadialEncoder、SolidSourceOver、AppendPlanReuse、LowLevelAtlasUpdateの各7件が合格。各構成0失敗・0 skip。

ColrAtlasでは空積でもMaskLoad/Render各2回、最上位再利用1回、入れ子の全面初期化1回・積0画素、保存・復元各2回を検査する。既存の兄弟paint、空・範囲外outline後のroot Solid、負の分数移動、Composite、空clip下の描画失敗、101pxの入れ子AAの検査に加え、100pxのQ/Rで全面boundsに透明画素・AA境界を含む三角形を描いた。単一clipと二重clipで全画素のalphaを比較し、後者が `(a*a+127)/255` に一致する。clip.ttfのSHA-256は `b9140deb7d4b6dd383a52a8059d27dfa2622d00696cbe4a1d94e817b2cf85a26`。両版でこのファイルを共有した。

## OFFの実APIと採否

Windows x64、Ryzen 5 3600、単一スレッド、affinityマスク4。MSVC 19.52.37029.0、Release /O2、FreeType 2.14.3、HarfBuzz 14.2.1。入力は同梱colr.ttfのGABHJLTU・LLLLLLLL、InterのDokuText、Notoの😀🌈🍎🚀。palette 0、foreground未指定。prepareはフォント準備済みの空アトラス、段落は入力中間に改行。各条件ウォームアップ3回・測定41回。以下は最初の両順のp10／中央値／p90、単位ms。列はプロセス実行順。

| Noto | AB 基準 | AB 候補 | BA 候補 | BA 基準 |
|---|---|---|---|---|
| 32 rasterizeLine | 0.685/0.762/1.095 | 0.504/0.525/0.582 | 0.640/0.664/0.770 | 0.712/0.797/0.887 |
| 32 prepareLine | 1.183/1.343/1.606 | 1.127/1.174/1.244 | 1.380/1.571/1.802 | 1.389/1.489/1.625 |
| 32 prepareText | 1.321/1.372/1.544 | 1.323/1.371/1.481 | 1.370/1.442/1.556 | 1.203/1.276/1.530 |
| 128 rasterizeLine | 2.866/3.149/3.969 | 3.352/3.432/3.694 | 3.434/3.662/3.958 | 2.873/2.974/3.331 |
| 128 prepareLine | 4.574/4.809/5.113 | 3.938/4.259/4.671 | 3.475/3.748/4.400 | 3.688/3.868/4.296 |
| 128 prepareText | 3.558/3.726/4.935 | 3.345/3.458/3.836 | 3.765/4.404/4.805 | 3.759/5.474/8.052 |

初回は対象0回の入力でも差が大きく、4入力で同版対照を追加した。続いて最も仕事量の大きいNotoだけで再確認した。各系列8ブロック。奇数はAB・AA・BA・BB、偶数は逆順。組ごとに新規プロセス2個を使用した。AB／BAは各組の短縮率 `100 × (1 − 候補中央値/基準中央値)` の中央値。AA／BBは同版の先行回に対する絶対変動率の中央値。全組を保存した。

| Noto単独 | AB %（候補が速い組） | BA %（候補が速い組） | AA変動 % | BB変動 % |
|---|---:|---:|---:|---:|
| 32 rasterizeLine | 4.50 (7/8) | 5.46 (7/8) | 8.34 | 12.19 |
| 32 prepareLine | 2.76 (6/8) | 6.15 (7/8) | 4.86 | 8.50 |
| 32 prepareText | 9.55 (6/8) | 0.92 (5/8) | 10.23 | 10.99 |
| 128 rasterizeLine | 11.06 (7/8) | −9.29 (3/8) | 10.79 | 13.98 |
| 128 prepareLine | 12.06 (7/8) | 6.03 (6/8) | 18.26 | 12.90 |
| 128 prepareText | 11.49 (7/8) | 0.15 (4/8) | 14.30 | 15.02 |

4入力を通した8ブロックでもNoto 128pxのAB／BAはrasterが+9.05／+0.71%、単行prepareが+3.59／+5.12%、段落prepareが+11.40／+8.11%。同版変動は各APIで12.74～22.79%。fixture混在128pxのrasterは−1.42／−1.43%で、同版変動5.06／17.68%。対象0回のInter 128pxのrasterにも+9.88／+2.38%の差があった。実行環境はCPUを専有しておらず、初回の対照の変動を調べた際には別プロセスの高いCPU使用率も観測した。変動の原因ごとの寄与はUNKNOWN。

128pxのrasterは再測定で版順によって符号が反転した。prepareは両順で候補が速い組も多いが差は同版対照と重なる。32px・fixture・反復L・Interを含め、今回の実APIから採用を支持できる条件は確定しなかった。候補の再評価には、同じビルドをCPU競合の小さい環境で測った両順・同版対照が必要。他CPU・OSでの性能は未測定。

## 再現と再集計

[圧縮JSONL](baselines/root-clip-windows-x64.jsonl.gz)には全API反復値、ONの仕事量、対象clip区間の41反復値を保存した。空交差は件数のみ。CSVは記録されない0回の区間も0として出力する。order内slotは0始まり。offのブロック0は初回、1～8は同版対照を含む再測定。notoはNoto単独のブロック1～8。

```powershell
$log = 'benchmarks/baselines/root-clip-windows-x64.jsonl.gz'
python -B benchmarks/root_clip_results.py $log > distributions.csv
python -B benchmarks/root_clip_results.py $log --pairs > pairs.csv
```

[Releaseビルドとparityの手順](MaskCopy.md#再集計再測定)でA・Bのライブラリを作る。最初の基準診断用ソースには [split.patch](root_clip/split.patch) を適用してONでビルドする。通常ON・OFFには適用しない。補足のAFモードを使うときは両版に候補の `benchmarks/RasterBench.cpp` を使う。実行はフォントが揃った候補リポジトリのルートから行う。colr.ttf・実フォントの識別情報は[基準の測定報告](ImageClear.md)を参照。各構成の実行ファイル・SHAを指定し、各runを個別のファイルに記録する。

```powershell
(Get-Process -Id $PID).ProcessorAffinity = [IntPtr]4
$cpu = 'AMD Ryzen 5 3600 6-Core Processor'
& $onExe 41 $sha $cpu --stage-samples  # diag-on, base-on, new-on
& $onExe 41 $sha $cpu --clip-depth     # diag-depth, base-depth, new-depth
& $offExe 41 $sha $cpu --solid-apis    # off-ブロック-順序-slot
& $offExe 41 $sha $cpu --solid-noto    # noto-ブロック-順序-slot
```

各標準出力を対応するrun名の `.jsonl` へ保存し、再集計コマンドに `--pack <出力ディレクトリ>` を付けると圧縮ログを再生成できる。
