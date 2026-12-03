# FreeTypeグリフマスクの行単位転記

Noto 4字・128pxで行単位転記を採用する。通常プローブOFFの独立プロセスで版順を反転しても、shaping済みraster、空アトラスへの単行・段落prepareの3 APIとも短縮した。32pxは3 APIとも効果未確定。基準Aは `e4c6051bb4b89baae61d6ef24e29068ac61b2738`、候補Bは `c56e941a1e7a0c89a2dd66fbb91d250a0e2b7547`。

## 実装と正しさ

FreeTypeが描画したbitmapの転記先と、ゼロ初期化済みのマスク自身のboundsを交差させる。空交差は行ポインタを求める前に終了する。各対象行で既存の `bitmapRow` を一度呼び、交差幅だけ `std::copy_n` で転記する。各宛先画素を一度だけ書くので、従来の `max(0, coverage)` と一致する。宛先strideはマスク全幅。元画像のpadding、負pitchの行順、親clipとの積は従来の責務に従う。[製品差分](https://github.com/poicurr/DokuText/compare/e4c6051bb4b89baae61d6ef24e29068ac61b2738...c56e941a1e7a0c89a2dd66fbb91d250a0e2b7547)

| 候補のローカル検証 | 合格 | 失敗 | skip |
|---|---:|---:|---:|
| Windows x64 Release、OFF、parityビルドのCTest全件 | 29 | 0 | 0 |
| Windows x64 Release、通常ON、下記の対象テスト | 7 | 0 | 0 |
| WSL2 Ubuntu、ASan＋UBSan、GlyphMaskCopy・ColrAtlas | 2 | 0 | 0 |

ONでは `GlyphMaskCopy`、`ColrAtlas`、`SingleGlyphCluster`、`OpaqueRadialEncoder`、`SolidSourceOver`、`AppendPlanReuse`、`LowLevelAtlasUpdate` が各1件合格。直接テストは製品のprivate転記関数に合成bitmapを渡し、独立した上から下へのcoverage配列を旧画素ループの座標に写して照合した。22,104配置でマスク全バイト、bounds、両端のガード領域、転記元に不一致0。正負pitchとpadding、四辺・角・空交差、大きい座標差、NULL、空bitmap、1行・1列・1画素、全256 coverageを含む。既存のColrAtlasで負の分数移動、範囲外・空outline、入れ子clip、AA、Composite、空clip下の失敗も検証した。[直接テスト](../tests/GlyphMaskCopyTest.cpp)

| 公開API比較 | 条件 | API | 比較したB | 不一致B |
|---|---:|---:|---:|---:|
| existing | 16 | 48 | 188,052,994 | 0 |
| radial | 12 | 36 | 101,157,479 | 0 |
| clusters | 4 | 12 | 50,438,916 | 0 |
| solid | 3 | 9 | 25,285,303 | 0 |
| 合計 | 35 | 105 | 364,934,692 | 0 |

両版で同じドライバ・フォントを使い、グリフ画像、全ページRGBA、寸法、bearing、advance、配置、entry、rect/UV、material、診断内容・位置、revisionを比較した。更新entry、upload plan、missing glyphsはドライバが記録する件数までが比較範囲。[入力一覧と比較手順](parity/README.md)

## 通常プローブONの仕事量

両版の150条件で追加数・ページ数・upload計画数が一致した。4,524組のstageを名前で対応させ、calls、pixels、論理B、最大幅・高さのすべてが一致した。下表はshaping済みrasterの `MaskCopy`。scopeは交差計算の後、空判定の前で、従来どおり転記元の面積を数える。交差内の実転記B数、CPU命令数、メモリ帯域は未計測。

| 入力 | px | 回数 | 転記元画素＝論理B | 最大幅×高さ | A中央値 µs | B中央値 µs |
|---|---:|---:|---:|---:|---:|---:|
| Noto | 32 | 48 | 11,468 | 34×36 | 13.6 | 3.8 |
| Noto | 128 | 48 | 170,523 | 136×142 | 169.9 | 11.7 |
| fixture混在 | 32 | 3 | 390 | 10×13 | 0.5 | 0.2 |
| fixture混在 | 128 | 3 | 6,188 | 40×52 | 6.0 | 0.8 |
| 反復L・Inter | 32・128 | 0 | 0 | — | — | — |

Noto 128pxの区間p10–p90はA 167.1–185.2 µs、B 11.1–12.7 µs。両サイズとも実描画4、paint訪問102、MaskLoad・MaskRender各48、直接prepareの追加4件。MaskInit・ClipSave・ClipMultiplyは各48回で、各区間の論理Bは32pxで62,553、128pxで1,000,848。clip積の対象画素はそれぞれ11,468、170,523。高水準の登録済み・計画後prepareは実描画0で、前者は追加0、後者は計画画像から新規追加。低水準prepareの更新用PageUpdateCopyは0 B。これらはONの仕事量で、時間の採否は次のOFF測定で判定した。

## プローブOFFの実API

Windows x64、Ryzen 5 3600、単一スレッド、CPU affinityマスク4。Visual Studio 18 2026、MSVC 19.52.37029.0、Release /O2、FreeType 2.14.3、HarfBuzz 14.2.1。palette 0、foreground未指定。各プロセスは同じベンチ・同じ入力順で各条件を3回ウォームアップして41回測定した。rasterはshaping済み、prepareは同一systemの空アトラス。段落は各入力の中間に改行を入れる。初回フォント準備と冷起動の評価は対象外。

最初のAB、BAの各41反復。各セルはp10／中央値／p90、単位ms。列は実行順。

| Noto | AB 基準A | AB 候補B | BA 候補B | BA 基準A |
|---|---|---|---|---|
| 32 rasterizeLine | 0.530/0.547/0.566 | 0.520/0.530/0.567 | 0.519/0.546/0.575 | 0.533/0.556/0.602 |
| 32 prepareLine | 1.108/1.154/1.220 | 1.153/1.202/1.311 | 1.143/1.184/1.296 | 1.145/1.202/1.282 |
| 32 prepareText | 1.107/1.147/1.254 | 1.115/1.178/1.373 | 1.116/1.180/1.296 | 1.130/1.169/1.276 |
| 128 rasterizeLine | 3.038/3.093/3.153 | 2.863/2.936/3.041 | 2.883/2.966/3.068 | 3.007/3.076/3.197 |
| 128 prepareLine | 3.711/3.788/3.894 | 3.580/3.679/3.928 | 3.536/3.649/3.763 | 3.751/3.868/4.028 |
| 128 prepareText | 3.709/3.787/3.889 | 3.600/3.707/4.010 | 3.567/3.668/3.915 | 3.774/3.872/3.949 |

### 対照と順序依存

最初の2組に続いて、4入力×2サイズ×3 APIでAB／BAを6組ずつ交互に測定した。各ペアの短縮率は100 × (1 − B中央値 / A中央値)。対照での値は下表のとおり。各セルはABの6組の中央値／BAの6組の中央値（%）。

| 入力 | px | rasterizeLine | prepareLine | prepareText |
|---|---:|---:|---:|---:|
| fixture混在 | 32 | 0.10/0.64 | 1.39/2.21 | 0.13/−3.58 |
| fixture混在 | 128 | 0.52/−0.06 | −1.18/−2.90 | −2.18/−0.48 |
| 反復L | 32 | −0.09/−0.28 | −1.22/4.09 | −0.43/−2.13 |
| 反復L | 128 | 0.97/0.40 | 0.61/−1.49 | 1.42/3.41 |
| Inter | 32 | 1.91/0.45 | 1.59/0.14 | −0.22/0.01 |
| Inter | 128 | 0.49/−1.01 | 0.58/−2.44 | 0.18/−4.70 |
| Noto | 32 | 2.70/0.23 | 2.06/0.19 | 0.69/3.28 |
| Noto | 128 | 4.78/7.36 | 4.11/5.14 | 4.39/6.75 |

Interのprepareでも数%の変動が出たため、Notoの6条件だけで同じ実行ファイルを連続起動する対照AA・BBを追加した。奇数ブロックはAB・AA・BA・BB、偶数は逆順で計6ブロック。AB／BA列は短縮率の中央値と候補が速かった組数。AA／BB列は同版の2回の中央値の差を先行回に対する絶対値%で示す。全組を集計した。

| Noto | AB %（組） | BA %（組） | AAの変動 % | BBの変動 % | 判定 |
|---|---:|---:|---:|---:|---|
| 32 rasterizeLine | 3.44（5/6） | 3.60（6/6） | 4.69 | 3.43 | 未確定 |
| 32 prepareLine | 3.83（5/6） | 0.38（4/6） | 3.93 | 4.13 | 未確定 |
| 32 prepareText | 4.26（4/6） | 0.22（3/6） | 3.22 | 3.03 | 未確定 |
| 128 rasterizeLine | 5.40（6/6） | 4.67（5/6） | 3.00 | 1.23 | 短縮 |
| 128 prepareLine | 4.80（6/6） | 4.35（5/6） | 0.95 | 1.51 | 短縮 |
| 128 prepareText | 4.53（6/6） | 3.12（5/6） | 2.26 | 0.76 | 短縮 |

128pxは3 APIとも同じ入力の同版変動を上回り、4入力を通す測定とNoto単独の測定で同じ方向だった。fixture混在の転記区間は短縮したが実APIの効果は未確定。反復L・Interは転記を通らない対照。他CPU・OS・コンパイラでの速度はUNKNOWN。

## 再集計・再測定

[圧縮JSONL](baselines/mask-copy-windows-x64.jsonl.gz)は実行ごとに版、順序、slot、各APIの41反復値と条件を持つ。通常ONは全stageの仕事量・中央値とMaskCopyの41反復値を保存した。次のコマンドで全OFF分布、ONのAPI・MaskCopy分布をµs単位のCSVに展開し、ONの仕事量とキャッシュ契約を再検査できる。

```powershell
python -B benchmarks/mask_copy_results.py benchmarks/baselines/mask-copy-windows-x64.jsonl.gz > timings.csv
```

再測定は両SHAの別ソースディレクトリを用意し、両版ともリポジトリルートから実行する。OFFは [parityビルド手順](parity/README.md) の `DOKU_TEXT_BUILD_TESTS` と `DOKU_TEXT_BUILD_RASTER_BENCH` をON、`DOKU_TEXT_RASTER_PROBES` をOFFにし、ターゲット `dokutext-parity` と `dokutext/DokuTextRasterBench` をReleaseビルドする。ONは各版のルートをcmakeのソースにし、同じx64依存で `DOKU_TEXT_RASTER_PROBES=ON` の `DokuTextRasterBench` をReleaseビルドする。ベンチは両SHAの既存ソースをそのまま使用する。各コマンドは新しいプロセスで、先頭の2引数は実行ファイルの版に合わせる。

```powershell
(Get-Process -Id $PID).ProcessorAffinity = [IntPtr]4
$cpu = 'AMD Ryzen 5 3600 6-Core Processor'
& $offExe 41 $sha $cpu --solid-apis  # 4入力、AB/BA交互、計14組
& $offExe 41 $sha $cpu --solid-noto  # 上表の同版対照を含む6ブロック
& $onExe  41 $sha $cpu --stage-samples  # 通常ONの150条件、各版1プロセス
```

フォントは同一ファイルを共有した。使用したcolr.ttfはSHA-256 `29531ec8a38425d7f5acd7db7d137a36e4fe939b8eea5bd4d1394630f4e1cea8`。実フォントのパスと識別子、clip.ttf、グループごとの比較オプションは[公開API比較](parity/README.md)に従う。
