# 通常プローブで見た残存コストと次の実装対象

**次の実装は、`rasterizeGlyphMask()` のFreeType bitmapからAlphaMaskへの転記（`MaskCopy`）を、切り詰め済み矩形の行単位コピーにする。** Noto 128pxのshaping済みrasterでは中央値171.1 µs［p10–p90 167.9–187.4］、48回、転記元170,523画素。同じ128pxの空アトラスへの高水準prepareLine／prepareTextでも175.1／169.4 µsだった。32pxでも13.7 µs［13.2–14.2］、48回、11,468画素だった。最大区間のRadialとSolidに比べ、どの仕事を省けるかをコードから特定でき、数値変換や初回用の表を導入する必要がない。今回の変更はベンチの反復値出力だけで、製品ソースの差分は0件。

## 実測と変更の線引き

| 検討した箇所 | 現HEADの実測 | 省ける仕事と維持する契約／判断に必要な測定 |
|---|---|---|
| **MaskCopy** | Noto 128pxで上記171.1 µs。fixture混在128pxでは6.0 µs・3回・6,188画素、反復LとInterでは0回 | マスクは毎回全面0で生成され、転記先座標は元bitmapの各画素と一対一なので、現在の `max(0, src)` は `src` と同じ。交差矩形から元・先の開始位置を一度決め、行ごとにcoverage byteをコピーすれば、画素ごとの範囲判定・宛先の読出し・最大値計算を省ける。必要な転記と全面0初期化は残る。 |
| Radial／Solid／Sweep | Noto 128pxのRadial 836.6 µs、Solid 778.7 µs。fixtureのSweepは混在647.1 µs、反復L 651.1 µs | 各区間はcoverage判定から色計算・格納までを含む。次にこれらを検討するなら、Radialは求解・補間、Solidは直接格納・一般合成、Sweepは角度計算・補間を対応する実入力で切り分ける。現行でさらに省ける時間、それぞれの関数の自己時間は **UNKNOWN**。境界・丸め・透明RGBを含む全バイト維持が必要。 |
| ClipMultiply／RootImage | Noto 128pxで240.0 µs・48回（積170,523画素、全面初期化1,000,848 B）、163.4 µs・4回（331,904 B） | ClipMultiplyは確保・全面0初期化と積の時間を含む。交差外0と親maskの復元が必要。RootImageでは `resize` 後の透明clearが同じ領域を再度書く。これらの候補を比較する段階で、積と初期化、resizeとclearを各々分けて測る。 |
| FreeType／PageInit／Snapshot | Inter 128pxのOutlineRender 491.7 µs・8回。空アトラスのPageInitは1–2枚、低水準段落のSnapshotは全ページを所有 | FTのcoverageを保ったまま省けるrender呼出は今回の8字から特定できない。PageInitの未使用領域は公開される透明RGBA、snapshotは後のcache変更から独立した全ページ・entry。確保・ゼロ書き込み・ページコピーの個別寄与や、利用側の所有権を変えずに省ける量は **UNKNOWN**。 |

行単位転記の検証では、現在の符号付き64bitのdest座標と半開矩形、全幅の宛先stride、`bitmapRow()` の正負pitch・行paddingを保つ。負の転記先、部分交差、完全範囲外、空bitmapで領域外を読まないこと、AAのcoverage、診断、paint訪問・FT load/render回数、最終RGBAと配置を確認する。LとInterは新しい転記経路を呼ばない対照になる。初回テーブル・保持キャッシュは不要。全画面の確保・初期化と実際の行コピーにかかる時間は残るため、API短縮量は **UNKNOWN**。採否は実装後に全バイト比較とOFFのAB／BAで判断する。[転記と矩形の実装](https://github.com/poicurr/DokuText/blob/884225d316f55a73424306aded3324e71e8ac1e0/src/adapter/render/ColrV1Renderer.cpp#L1441-L1485)

## 入力ごとのshaping済みraster

`DokuText::rasterizeLine` のON中央値。API列は全体の参考値（µs）。順位欄は **区間名、µs／回数／画素数／論理B** の順。親のRasterLine・SingleGlyphを順位から外し、入れ子のGraphBoundsとClipBoxMaskは子のBoundsLoad・ClipBoxFTだけを順位対象にした。FT load/renderの画素数・Bの0はカウンター未設定を示す。各値は同一APIの41反復を別々に集計した中央値。

| 入力 | px | API | 1位 | 2位 | 3位 | 4位 |
| --- | --- | --- | --- | --- | --- | --- |
| fixture混在 | 32 | 162.1 | SweepPixels 43.9／1／400／0 | ComposePixels 28.7／1／400／0 | LinearPixels 18.4／1／400／0 | RadialPixels 7.8／1／400／0 |
| fixture混在 | 128 | 1,884.4 | SweepPixels 647.1／1／5,929／0 | ComposePixels 427.7／1／5,929／0 | LinearPixels 254.7／1／5,929／0 | RadialPixels 105.8／1／5,929／0 |
| 反復L | 32 | 58.7 | SweepPixels 43.4／1／400／0 | ClusterNormalize 2.6／8／3,200／0 | ClusterCopy 0.7／8／3,200／12,800 | OutlineLoad 0.5／1／0／0 |
| 反復L | 128 | 716.1 | SweepPixels 651.1／1／5,929／0 | ClusterNormalize 34.8／8／47,432／0 | RootImage 6.2／1／5,929／23,716 | ClusterCopy 4.9／8／47,432／189,728 |
| Inter | 32 | 136.6 | OutlineRender 86.4／8／0／0 | OutlineLoad 25.5／8／0／0 | BitmapExpand 7.6／8／2,552／10,208 | ClusterNormalize 4.8／8／2,552／0 |
| Inter | 128 | 688.5 | OutlineRender 491.7／8／0／0 | BitmapExpand 99.7／8／39,617／158,468 | ClusterNormalize 46.2／8／39,617／0 | OutlineLoad 26.7／8／0／0 |
| Noto | 32 | 546.3 | SolidPixels 118.5／47／10,346／0 | MaskLoad 95.2／48／0／0 | MaskRender 78.8／48／0／0 | RadialPixels 61.2／1／1,190／0 |
| Noto | 128 | 3,004.3 | RadialPixels 836.6／1／19,040／0 | SolidPixels 778.7／47／152,707／0 | ClipMultiply 240／48／170,523／1,000,848 | MaskRender 233.1／48／0／0 |

Noto 128pxの第5位が選定したMaskCopy。32pxの上位には48回ずつのFT load/renderが入り、fixture混在・反復LではSweep、InterではFreeTypeの輪郭描画が両サイズで最大となる。fixtureのComposePixelsには両画像のpremul変換、合成、格納が含まれる。全stageの分布は末尾の再集計手順で取得できる。

## 空アトラスへの追加

`TextSystem::prepareLine / prepareText`。以下の時間は **単行／段落の中央値（µs）**。空アトラスへの直接prepareそのものを計時した。Shapeは単行ではShapeLine、段落ではShapeTextの親区間。PageInitは実ページの0初期化、AtlasCopyはグリフの転記。仕事量列はline/text共通の **回数／画素数／論理B**。

| 入力 | px | API | Shape | PageInit | PageInit量 | AtlasCopy | AtlasCopy量 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| fixture混在 | 32 | 1,351.8／1,331.8 | 27.9／35.8 | 1,105.5／1,055.1 | 2／2,097,152／8,388,608 | 4.1／4.0 | 8／2,670／10,680 |
| fixture混在 | 128 | 3,244.8／3,031.2 | 30.0／36.3 | 1,091.9／1,002.3 | 2／2,097,152／8,388,608 | 55.7／53.0 | 8／39,734／158,936 |
| 反復L | 32 | 607.5／791.7 | 17.0／31.2 | 520.6／643.5 | 1／1,048,576／4,194,304 | 0.7／1.3 | 1／400／1,600 |
| 反復L | 128 | 1,247.0／1,255.6 | 26.5／34.2 | 504.0／488.7 | 1／1,048,576／4,194,304 | 8.0／7.9 | 1／5,929／23,716 |
| Inter | 32 | 820.1／835.5 | 34.7／42.2 | 592.4／590.9 | 1／1,048,576／4,194,304 | 4.4／4.5 | 8／2,552／10,208 |
| Inter | 128 | 1,349.7／1,502.4 | 35.0／44.8 | 492.1／550.1 | 1／1,048,576／4,194,304 | 61.7／67.4 | 8／39,617／158,468 |
| Noto | 32 | 1,175.2／1,167.6 | 20.7／27.5 | 509.4／506.2 | 1／1,048,576／4,194,304 | 6.8／6.9 | 4／5,186／20,744 |
| Noto | 128 | 3,838.6／3,663.5 | 17.8／16.2 | 577.8／549.7 | 1／1,048,576／4,194,304 | 108.1／106.1 | 4／82,976／331,904 |

EnsureはPackを、PackはPageInit・AtlasCopyを含み、段落のShapeText・LayoutText・DrawTextにはそれぞれの単行処理が入る。Snapshotは低水準の段落draw構築で取る全cacheの所有コピーで、高水準prepareのPageInitとは別の契約。次表は低水準 `DokuText::prepareLine / prepareText` の空アトラスでのON中央値（µs）。すべてのケースで内部更新結果のPageUpdateCopyは0回・0 B。

| 入力 | px | 単行API | 段落API | 段落Snapshot | Snapshot量（回／ページRGBA B） |
| --- | --- | --- | --- | --- | --- |
| fixture混在 | 32 | 1,201.6 | 3,841.5 | 2,489.7 | 1／8,388,608 |
| fixture混在 | 128 | 3,118.4 | 5,809.5 | 2,552.2 | 1／8,388,608 |
| 反復L | 32 | 651.9 | 1,918.3 | 1,166.5 | 1／4,194,304 |
| 反復L | 128 | 1,313.3 | 2,520.3 | 1,134.1 | 1／4,194,304 |
| Inter | 32 | 737.3 | 1,919.2 | 1,142.7 | 1／4,194,304 |
| Inter | 128 | 1,410.7 | 2,854.9 | 1,234.1 | 1／4,194,304 |
| Noto | 32 | 1,097.4 | 2,326.2 | 1,142.6 | 1／4,194,304 |
| Noto | 128 | 3,845.4 | 4,970.0 | 1,139.4 | 1／4,194,304 |

## 登録済みと計画後

高水準prepareの **描画0** は、4入力 × 2サイズ × 2 API × 2状態の全32ケースで確認した。登録済みは要求クラスタが全件atlas hit、追加・新規ページ・uploadは0。計画後のprepareはatlas missから保持画像を使って新規追加する。表の件数は両サイズ・両APIで共通。反復Lのpending再利用7回はplan由来の1件と別に数える。計画自体は描画し、追加0件。いずれもplan保持Bと後続prepare再利用Bが一致し、保持上限到達は0。

| 入力 | 登録済みhit | plan実描画 | 後続の計画画像／pending再利用 | 後続の追加／ページ／upload | 再利用B 32px／128px |
| --- | --- | --- | --- | --- | --- |
| fixture混在 | 8 | 8 | 8／0 | 8／2／2 | 10,680／158,936 |
| 反復L | 8 | 1 | 1／7 | 1／1／1 | 1,600／23,716 |
| Inter | 8 | 8 | 8／0 | 8／1／1 | 10,208／158,468 |
| Noto | 4 | 4 | 4／0 | 4／1／1 | 20,744／331,904 |

高水準の各状態で実際に残るAPI時間（中央値µs）。各欄は単行／段落の順。plan列は `TextSystem::buildTextAtlasAppendPlan`、計画後列は後続prepareのみを計時した。低水準の登録済みprepareは同じ入力を再描画し、追加0件になる。

| 入力 | px | 登録済みprepare | plan単独 | 計画後prepare |
| --- | --- | --- | --- | --- |
| fixture混在 | 32 | 53.3／73.6 | 206.2／205.1 | 1,123.3／1,094.4 |
| fixture混在 | 128 | 57.4／80.0 | 2,003.1／1,885.4 | 1,191.8／1,117.7 |
| 反復L | 32 | 46.0／83.6 | 88.9／109.6 | 643.8／730.5 |
| 反復L | 128 | 32.3／47.2 | 699.7／702.3 | 570.7／568.5 |
| Inter | 32 | 35.7／54.1 | 168.3／166.1 | 555.6／581.4 |
| Inter | 128 | 37.9／61.6 | 718.1／768.0 | 618.6／745.4 |
| Noto | 32 | 22.4／35.7 | 572.0／577.7 | 560.7／590.4 |
| Noto | 128 | 43.1／64.0 | 3,117.1／3,006.6 | 728.2／652.7 |

## 測定条件と再集計

基準・製品ソース `884225d316f55a73424306aded3324e71e8ac1e0`。その通常プローブを新規ディレクトリでReleaseビルドした。追加の画素分岐分類、LUT初回計数、入力採取は適用していない。ベンチの `--stage-samples` は既に各反復へ蓄積した値を計時後に出力する。OFFによる採用評価は[前回の報告](SolidPaintDecode.md)のまま。

Windows x64、Ryzen 5 3600、単一スレッド・affinity mask 4、MSVC 19.52.37029.0、Release /O2、FreeType 2.14.3、HarfBuzz 14.2.1。palette 0、foreground未指定。Notoは `😀🌈🍎🚀`。段落は各文字列を中央で改行する。SHA-256はcolr.ttf `29531ec8a38425d7f5acd7db7d137a36e4fe939b8eea5bd4d1394630f4e1cea8`、Inter `3e5f90a0138b38de4cf4d779ad78391974ea1df776b9164842bdcbb60ce383c5`、Noto `69f216a4ec672bb910d652678301ffe3094c44e5d03276e794ef793d936a1f1d`。

- 通常はウォームアップ3回・測定41回。既存のfirstケースのみ、毎回新しいsystemから開始する41回で独立のウォームアップはない。150 API・状態・入力条件には既存の低水準経路、計画単独／ペア、gradient対照6条件も含む。最遅glyphのランキングは既存ベンチの上位10行。前回の候補版ONログとは処理量だけを照合し、診断専用stageを除く全4,524区間レコードの回数・画素・B・最大寸法、および150条件の追加・ページ・upload数が一致した。
- [圧縮JSONL](baselines/standard-stage-884225d-windows-x64.jsonl.gz) にAPI全体と実行stageの全反復を収録。各stageは `[calls, median_ns, pixels, bytes, maxWidth, maxHeight, ns_samples]`。最後の配列はAPIと同じ反復順の41値で、1値はその反復中の同名区間の合計。回数・処理量は反復間の一致をベンチで検査する。未出現stageは0。count/bytesのみの記録には時間が付かず、画素・Bが未計数のループでも実際のメモリアクセスは生じる。0 nsには時計分解能未満も含む。論理Bはコード上の対象量。実際のメモリ帯域・割当回数は未測定。
- CSVには各区間のp10／中央値／p90（µs、昇順5／21／37番目）を出す。再集計時にAPI150条件・stageの保存済み中央値とキャッシュの仕事量契約を照合する。Paintは訪問数。stage間には未計時部分もある。包含時間と子時間、別々の中央値は加算せず、ONとOFFの差分による自己時間配賦も行わない。他CPU・コンパイラ・実フォント全般への効果は未検証。

PowerShell 7でリポジトリルートから実行する。再集計だけなら末尾のPythonコマンドだけでよい。ベンチの標準出力はUTF-8 JSONL。

```powershell
$d = 'build/standard-stage-884225d'
cmake -S . -B $d -G 'Visual Studio 18 2026' -A x64 -DCMAKE_TOOLCHAIN_FILE=C:/dev/vcpkg/scripts/buildsystems/vcpkg.cmake -DVCPKG_MANIFEST_INSTALL=OFF "-DVCPKG_INSTALLED_DIR=$PWD/build/vcpkg_installed" -DDOKU_TEXT_BUILD_TESTS=ON -DDOKU_TEXT_BUILD_RASTER_BENCH=ON -DDOKU_TEXT_RASTER_PROBES=ON
cmake --build $d --config Release --target DokuTextRasterBench
(Get-Process -Id $PID).ProcessorAffinity = [IntPtr]4
& "$d/Release/DokuTextRasterBench.exe" 41 '884225d316f55a73424306aded3324e71e8ac1e0' 'AMD Ryzen 5 3600 6-Core Processor' --stage-samples > "$d/raw.jsonl"
$env:PYTHONIOENCODING = 'utf-8'
python benchmarks/standard_stage_summary.py benchmarks/baselines/standard-stage-884225d-windows-x64.jsonl.gz > stages.csv
```

同じスクリプトに `"$d/raw.jsonl"` を渡すと再測定分を集計できる。
