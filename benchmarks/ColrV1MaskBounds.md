# COLRv1のマスク矩形と実走査量

Noto Color Emojiの4字・128pxで、shaping済みの `DokuText::rasterizeLine` のOFF中央値は5.728 → 4.080 ms。計測順を反転したBでも6.005 → 4.300 msだった。空アトラスに直接追加する `TextSystem::prepareLine` と `prepareText` も、両バッチで短縮した。

## マスクの処理量

1 API呼び出し当たりのON計測。下の件数・処理量はshaping済みrasterと、高水準の空アトラスへの直接prepareで一致する。Solidと積の画素数はゼロcoverageを含む、実際にループを走査した矩形面積の合計。最後の列はcombined maskのゼロ初期化、元のglyph maskのゼロ初期化（`MaskInit`）、親mask保存（`ClipSave`）の**各々**に残る論理バイト数。

| 入力 | px | Solid 回数 | Solid 画素 基準 → 変更後 | clip積 回数 | clip積 画素 基準 → 変更後 | 全面初期化・保存の各B 両版共通 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| fixture 混在 | 32 | 5 | 2,000 → 1,190 | 3 | 1,200 → 390 | 1,200 |
| fixture 混在 | 128 | 5 | 29,645 → 18,046 | 3 | 17,787 → 6,188 | 17,787 |
| Noto 4字 | 32 | 47 | 61,363 → 10,346 | 48 | 62,553 → 11,468 | 62,553 |
| Noto 4字 | 128 | 47 | 981,808 → 152,707 | 48 | 1,000,848 → 170,523 | 1,000,848 |
| fixture L×8、Inter | 32 / 128 | 0 | 0 → 0 | 0 | 0 → 0 | 0 |

Noto 128pxではpaint訪問102回、実グリフ描画4回、描画経路のFreeType load 52回（うちmask 48）、render 48回、ClipBoxの `FT_Outline_Get_Bitmap` 4回を維持した。fixture混在はpaint 15、実描画8、load 13（うちmask 3）、render 5、ClipBox 6。アトラス追加はNoto 4件、fixture混在8件。高水準の計画後prepareはそれぞれ4件・8件を再利用して実描画0、登録済みは実描画・追加とも0。低水準の登録済みprepareは従来どおり描画する。

Noto 128pxのshaping済みrasterのON-A中央値で、`SolidPixels` は1.631 → 0.905 ms、`ClipMultiply` は0.968 → 0.244 ms。後者の区間にはcombinedの確保・全面ゼロ初期化と積ループが含まれる。そのbytes列は全面初期化量、pixels列は実際の積の回数である。別区間の `MaskInit` は0.020 → 0.018 ms、`ClipSave` は0.033 → 0.032 ms。帯域やheap allocationの実測値は含まない。

## API総時間

単位はms。A列はプローブOFFの中央値［p10–p90］、B列は実行順反転時のOFF中央値。rasterはshaping済みの `DokuText::rasterizeLine`、prepareはフォント準備済みの同一 `TextSystem` と新しい空アトラス。低水準prepare、登録済み・計画後の結果、およびBのp10–p90もCSVに収録した。[ケース別CSV](baselines/colrv1-mask-bounds-windows-x64.csv)

| 入力 | px | API | 基準 A | 変更後 A | 基準 B → 変更後 B |
| --- | ---: | --- | ---: | ---: | ---: |
| fixture 混在 | 32 | rasterizeLine | 0.176［0.169–0.199］ | 0.178［0.170–0.219］ | 0.175 → 0.173 |
| fixture 混在 | 32 | prepareLine | 1.348［1.314–1.410］ | 1.359［1.323–1.450］ | 1.355 → 1.407 |
| fixture 混在 | 32 | prepareText | 1.459［1.339–1.665］ | 1.388［1.336–1.523］ | 1.369 → 1.390 |
| fixture 混在 | 128 | rasterizeLine | 2.196［2.159–2.250］ | 2.191［2.154–2.303］ | 2.190 → 2.174 |
| fixture 混在 | 128 | prepareLine | 3.552［3.373–4.238］ | 3.443［3.365–3.564］ | 3.447 → 3.564 |
| fixture 混在 | 128 | prepareText | 3.343［3.250–3.447］ | 3.430［3.296–3.779］ | 3.313 → 3.330 |
| fixture L×8 | 32 | rasterizeLine | 0.078［0.075–0.081］ | 0.080［0.075–0.088］ | 0.078 → 0.080 |
| fixture L×8 | 32 | prepareLine | 0.582［0.569–0.605］ | 0.604［0.574–0.681］ | 0.647 → 0.690 |
| fixture L×8 | 32 | prepareText | 0.600［0.586–0.627］ | 0.607［0.589–0.737］ | 0.751 → 0.806 |
| fixture L×8 | 128 | rasterizeLine | 0.989［0.980–1.018］ | 1.011［0.988–1.096］ | 0.997 → 1.135 |
| fixture L×8 | 128 | prepareLine | 1.266［1.254–1.315］ | 1.311［1.267–1.594］ | 1.341 → 1.528 |
| fixture L×8 | 128 | prepareText | 1.304［1.277–1.371］ | 1.311［1.288–1.433］ | 1.323 → 1.345 |
| Inter | 32 | rasterizeLine | 0.146［0.142–0.152］ | 0.147［0.142–0.171］ | 0.177 → 0.150 |
| Inter | 32 | prepareLine | 0.811［0.799–0.861］ | 0.751［0.691–0.852］ | 0.980 → 0.876 |
| Inter | 32 | prepareText | 0.712［0.691–0.762］ | 0.778［0.722–0.947］ | 1.070 → 0.845 |
| Inter | 128 | rasterizeLine | 0.850［0.839–0.953］ | 0.867［0.840–0.955］ | 0.877 → 0.860 |
| Inter | 128 | prepareLine | 1.548［1.486–1.650］ | 1.569［1.484–1.921］ | 1.911 → 1.599 |
| Inter | 128 | prepareText | 1.530［1.487–1.585］ | 1.531［1.462–1.644］ | 1.590 → 1.638 |
| Noto 4字 | 32 | rasterizeLine | 0.694［0.683–0.718］ | 0.604［0.596–0.673］ | 0.712 → 0.657 |
| Noto 4字 | 32 | prepareLine | 1.282［1.262–1.356］ | 1.195［1.168–1.355］ | 1.339 → 1.271 |
| Noto 4字 | 32 | prepareText | 1.324［1.282–1.433］ | 1.234［1.191–1.534］ | 1.296 → 1.209 |
| Noto 4字 | 128 | rasterizeLine | 5.728［5.492–5.856］ | 4.080［3.869–4.325］ | 6.005 → 4.300 |
| Noto 4字 | 128 | prepareLine | 6.407［6.273–6.682］ | 4.856［4.680–5.094］ | 6.541 → 5.172 |
| Noto 4字 | 128 | prepareText | 6.419［6.236–6.620］ | 5.099［4.816–5.763］ | 7.000 → 5.155 |

fixture混在では走査量が減ったが、128pxの3 APIすべてでAのp10–p90が重なり、一貫したAPI時間の改善は確認できなかった。反復LはSweep、Interは通常アウトラインで、今回の2ループの呼び出しは0回。これらの時間変動も表に含めた。

## 画素と診断の照合

基準 `c8860538cfd2f87a39c2db355d75af39dd284bf3` と実装 `30bc5a73137e77f2c8058edfb48636aa42efa1bb` のReleaseライブラリに同じ比較プログラムをそれぞれリンクした。shaping後のraster、空アトラスへの単行・段落prepareに対し、グリフ画像、アトラス全ページRGBA、寸法、bearing・advance、配置、entry・rect・UV、診断の内容・位置、revision・追加件数を順序付きで書き出し、全バイトを比較した。

- 新規clip fixtureと既存colr fixtureの全文字を32・100・101・128pxで比較。ベンチ4入力も32・128pxで比較。合計16入力条件・48 API結果、188,052,994 Bが一致した。ファイル名順で連結したSHA-256は `f06d65e5e636235ebecbb1725385805e1c4eb8387571828f7741d4d355191f6d`。
- `ColrAtlasTest` に、交差と空交差を読むgradient、clip復元後の兄弟paint、空輪郭・画面外のあとに描くroot Solid、分数移動で左と上へはみ出すAA輪郭、外側clip内のCompositeと兄弟、空clip下の不正なpalette、AA境界における積の丸めを追加した。ONでは空交差でも子paintとFreeType処理を実行し、Solidの走査が0画素になることを検査する。
- Windows ReleaseのCTestはON・OFFとも26件合格、失敗0、skip 0。`AppendPlanReuseTest`、`LowLevelAtlasUpdateTest`、`ColrAtlasTest` を含む。低水準の更新用ページコピーは0 Bを維持し、fixture混在・128pxの段落snapshotは8 MiB・全8 entryを独立所有した。

## 再現条件

2026-12-03 UTC、Windows x64、AMD Ryzen 5 3600、affinity mask 4、単一スレッド。MSVC 19.52.37029.0 Release（/O2 /Ob2 /DNDEBUG /MD）、FreeType 2.14.3、HarfBuzz 14.2.1。palette 0、foregroundColor未指定、1024²のRGBAページ・padding 1。入力はfixture `GABHJLTU`、`LLLLLLLL`、Inter `DokuText`、Noto `😀🌈🍎🚀`。段落では入力中央に改行を挿入した。既存フォントのSHA-256は従来と同じ。新規 `tests/fixtures/clip.ttf` は `5ea344952e243f8821b0a0ed2030d7efd27032742e38708bfdc3145779efe4cd`。[ベンチ手順と既存フォントの識別情報](RasterBaseline.md)

基準版を先に実行し、各版ともOFF-A → ON-A → ON-B → OFF-B。各バッチ150ケース、各条件41回、ウォーム条件は事前に3回実行。全8バッチがexit 0。A・B双方で、全150ケースの実行回数・追加件数・計測対象バイト数が両版で一致した。計測対象の画素数の差はSolidとclip積に限られた。CSVは指定3 APIと低水準prepare・キャッシュ状態の対照を含む88ケース×2版。時間はns、件数・画素数・バイト数は1 API当たりで、`added` 等の −1 は対象外を示す。Windows以外の性能と実アプリのフレーム時間は未測定。
