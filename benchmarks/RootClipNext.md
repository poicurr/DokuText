# root clip再利用後の残存区間と次の候補

次の候補は **最上位 `ClipSave` で親 `AlphaMask` の所有権をスタックに移す** 変更1件。基準はroot clip再利用を含む `88d6e94163c000214c4f395520f4c3647aaa46bb`。Noto 4字・128pxのshaping済みrasterでは、最上位pushのたびに親マスクをコピーしている。48回・1,000,848 Bの転記を省ける。候補のOFF API短縮量は `Unknown`。[root clip再利用の採用根拠](RootClipFixedOff.md)

## 残存区間

`😀🌈🍎🚀` のshaping済み `DokuText::rasterizeLine`、128px、palette 0、foreground未指定。保存済みの通常ON `new-on` から該当1条件を抽出した。API全体、ClipSave、ClipChildReuseは圧縮ログに収録された41反復から再集計できる。表の他区間、RasterLine、SingleGlyph、ClipBoxFTは圧縮ログの保存中央値を参照した。実行時のローカル原ログでは、これらの区間も41反復から中央値の一致を確認した。Windows x64、Ryzen 5 3600、affinity mask 4、MSVC 19.52.37029.0 Release /O2、FreeType 2.14.3、HarfBuzz 14.2.1。ウォームアップ3回。[通常ONログ](baselines/root-clip-windows-x64.jsonl.gz) · [計測条件と再現手順](RootClipReuse.md)

API全体のON中央値は2,955.9 µs（p10–p90 2,383.7～3,634.3 µs）。参考となる包含区間 `RasterLine` は1回・2,954.1 µs、`SingleGlyph` は4回・2,724.4 µs。以下の時間は各区間の独立した中央値。包含区間を行の順位や合計には使わない。

| 区間 | 中央値 µs | 回数 | 記録画素数 | 論理B | 計数範囲 |
|---|---:|---:|---:|---:|---|
| RadialPixels | 1,010.6 | 1 | 19,040 | — | 走査矩形。補間10,437画素 |
| SolidPixels | 957.9 | 47 | 152,707 | — | 走査矩形 |
| MaskRender | 256.8 | 48 | — | — | FreeTypeのマスク描画 |
| MaskLoad | 123.6 | 48 | — | — | FreeTypeのマスクロード |
| ClusterNormalize | 106.5 | 4 | 82,976 | — | 透明RGBAの正規化 |
| ClipBoxAlpha | 53.3 | 4 | 82,976 | — | alpha適用ループ |
| **ClipSave** | **33.1** | **48** | **1,000,848** | **1,000,848** | 親マスク全面のコピー |
| ClusterCopy | 29.2 | 4 | 82,976 | 331,904 | グリフ画像のコピー |
| MaskInit | 21.1 | 48 | — | 1,000,848 | 子マスク初期化 |
| ClipBoxMask | 20.0 | 4 | 82,976 | 82,976 | ClipBoxマスク生成。子のClipBoxFTを内包 |
| RootImage | 17.5 | 4 | 82,976 | 331,904 | root RGBA初期化 |
| MaskCopy | 13.6 | 48 | 170,523 | 170,523 | 転記元bitmap寸法 |
| ClipChildReuse | 8.8 | 48 | — | — | 最上位の子の所有権引き継ぎ |

「—」はプローブが量を記録しない項目。コピーの場合は対象面積を画素数としている。ClipBoxFTは4回・17.8 µsで、親のClipBoxMaskに含まれる。入れ子の `ClipMultiply` は0回。RadialとSolidが最大の区間だが、区間内のどの処理を安全に省けるかはこのプローブから特定できない。ClipSaveでは対象の操作と量をソースから特定でき、画素演算の変更を伴わない。

## 次の候補

| 項目 | 内容 |
|---|---|
| 現在のコスト | `m_clipStack.push_back(m_clipMask)` が親のvectorを複製する。Noto 128pxは48回・1,000,848 B、p10／中央値／p90は25.4／33.1／54.7 µs。区間にはvectorとスタックの保存処理が入る。確保単体の時間は `Unknown`。 |
| 省ける具体的な仕事 | push前にstackが空の経路で、親のcoverageバッファとbounds・寸法をまとめてスタックへmoveし、currentへ既存どおり子を渡す。popはスタックから親をmoveして復元する。親バッファの複製と1,000,848 Bの論理コピーを省く。入れ子では従来のコピーと積を使う。スタックの要素確保と子マスクの生成は引き続き必要。 |
| 維持する画素契約 | currentのcoverage byte、寸法、bounds、空領域のゼロを維持する。最上位からpopすると全255・全域boundsが復元され、後続の兄弟paintが同じcoverageを読む。入れ子では同じ親を積に使い、AAの丸め、公開RGBA・配置・診断、push/popの順序を維持する。 |
| 効果判定に必要な最小の測定 | 既存の `ColrAtlasTest` と公開出力の全バイト照合で、空・範囲外clip後のroot Solid、兄弟paint、入れ子AA、失敗診断を確認。通常ONのNoto 128pxで保存・復元48回と子マスク再利用48回を確認し、最上位の親コピーを48回・1,000,848 Bから0にする。保存の対象面積を維持しつつ、実際にコピーした論理Bは分けて記録する。入れ子を含む既存fixtureで通常合成とそのコピー量を確認する。OFFはshaping済みNoto 128pxを主対象に、新規プロセスでAB／BAとAA／BBを同じブロックに置く。Interを対象外対照として評価し、各プロセスの41反復中央値で対応差を比較する。 |

バッファの割当て先やキャッシュへの影響は `Unknown`。区間中央値33.1 µsをOFF実APIの予想短縮量には使わない。採否は同版対照と版順を含む実APIの対応差で判断する。候補コードの実装と比較測定は次工程。
