# 最上位clipの親マスク保存をmoveに変更

**親マスクmoveを製品へ採用。コピー削減を確認し、OFFのAPI改善量は `Unknown`。** Noto 128pxで1,000,848 Bの親coverageコピーを省いた。固定4ブロックのOFFでは同版変動と版間差が重なったため、この測定で評価を終了した。基準Aはroot clipの子再利用済み `88d6e94163c000214c4f395520f4c3647aaa46bb`。候補Bは `ca93f78f76ade8b27b41b183cd1e0f2d8ba8c348`。作業開始点は `9b7fde08c8a0df65cf297a8450eb2da2d3c93e14`。[製品・テスト差分](https://github.com/poicurr/DokuText/commit/ca93f78f76ade8b27b41b183cd1e0f2d8ba8c348)

## 製品差分と通常ONの仕事量

`pushClipMask()` はpush前の空stackで最上位を判定する。親の寸法を `ClipSave` に記録してから、最上位は親をスタックへmoveし、既存の分岐で直ちに子をcurrentへmoveする。入れ子は親をコピーし、従来どおり現在の親と子で積を求める。popは保存済みの親をmoveして復元する。

| 項目、128pxのshaping済みraster 1回当たり | Noto 4字 A→B | clip.ttfのAF A→B |
|---|---:|---:|
| 親保存回数 | 48→48 | 3→3 |
| 親復元回数 | 48→48 | 3→3 |
| 最上位の親move回数 | 0→48 | 0→2 |
| 親コピー回数 | 48→0 | 3→1 |
| 保存対象面積 | 1,000,848画素 | 17,787画素 |
| 親coverageのコピー量 | 1,000,848→0 B | 17,787→5,929 B |
| 入れ子の合成回数／積画素／combined初期化B | 0／0／0 | 1／520／5,929 |

`ClipSave.pixels` と最大寸法は保存した親の面積・寸法。move経路で走査した画素の計数ではない。 `bytes` は複製したcoverageの論理B。候補のmove回数は `ClipChildReuse.calls`、コピー回数は `ClipSave.calls - ClipChildReuse.calls` から得られる。

基準は保存済みの通常ON `new-on`、`new-depth`、候補は今回の通常ON。通常150条件とAFの補足4条件で、`ClipSave.bytes` 以外の全stageの回数・画素数・論理B・最大寸法を照合した。子のMaskInit・MaskCopy、paint訪問、FreeType、実描画、アトラス追加・uploadなどが一致した。登録済み・計画後prepareの描画は0、低水準の更新用ページコピーも0 B。

| ClipSave | 基準p10／中央値／p90 µs | 候補p10／中央値／p90 µs |
|---|---|---|
| Noto 128px | 25.4／33.1／54.7 | 1.5／2.1／2.5 |
| AF 128px | 4.4／5.5／7.0 | 2.2／2.5／3.2 |

各時間は41反復の通常ON区間値。測定時期の異なるログを参照した。採否は次節のOFFの対応差で判断した。

## 正しさ

同じ比較ドライバ、フォントと依存ライブラリで、既存の35条件・105 API結果を全バイト照合した。existing 48結果／188,052,994 B、radial 36結果／101,157,479 B、clusters 12結果／50,438,916 B、solid 9結果／25,285,303 B。合計 **364,934,692 B、不一致0**。RGBA、配置、bearing、advance、entry、UV、material、診断、revisionなど、ドライバの記録対象を比較した。[記録形式と比較方法](parity/README.md)

ローカルWindows ReleaseのON／OFFで対象7テストを実行し、各7合格・0失敗・0 skip。ColrAtlasTestのC／Pで保存・復元各2回、保存面積7,200画素、親コピー3,600 Bを検証した。子再利用1回、入れ子合成1回、積0画素、combined初期化3,600 Bも一致した。空・範囲外clip後のroot Solid、兄弟paint、Composite、分数移動、全面boundsの入れ子AA、空交差内の不正paintの診断は既存ケースで検証した。

## 固定OFF実行物と対応差

Windows x64 build 26100、Ryzen 5 3600、MSVC 19.52.37029.0 Release /O2、FreeType 2.14.3、HarfBuzz 14.2.1。同じベンチソースを使用し、同梱7 DLLと共有する入力フォントをハッシュで照合した。Aは前回固定した子再利用済み実行物、Bは今回の候補から新規ビルドした。マニフェストにSHA-256、依存ファイル、電源設定、実行順を記録した。

- Aのexe SHA-256は `32351a10f6152bc95c486cebe3182fc529b24655605957a83b3951608e80c250`。
- Bのexe SHA-256は `014f8481ae02241461de9dc4d7c5752c18e02ede7216e766b83381841ec4410f`。

実行前に4ブロックを固定した。1・3はAB→AA→BA→BB、2・4は逆順。各プロセスでウォームアップ3回・測定41回、各APIの中央値を1観測。全32プロセスはaffinity mask 4、Normal優先度、AC高パフォーマンス。対象はNoto 128pxのshaping済み `DokuText::rasterizeLine`、対照はInter。ベンチ `--solid-apis` の出力は全条件を保存した。本測定は2026-12-04の07:51:42.944～07:52:47.213 JST。ホストのCPU busyは12.9～68.2%。論理CPU 2のbusyからベンチのCPU tickを引いた概算は0.0～36.5%（中央値1.8%）。個別プロセスやキャッシュの寄与は `Unknown`。

先に旧ランナーの予備ゲート付きで起動した際、32px対照の同版変動が最大37.09%（128px全条件では最大6.43%）でゲートが止まり、その起動では本測定は実行されなかった。予備8プロセスを別系列で保持した。今回指定された4ブロックは `--main-only` で別に固定し、全組を集計した。

| 128px rasterizeLine | 順序 | 基準／先行 µs | 候補／後続 µs | 対応差 µs 最小／中央値／最大 | 短縮率 % 最小／中央値／最大 |
|---|---|---:|---:|---|---|
| Noto | AB | 2,592.1 | 2,517.3 | −1,127.3／116.2／375.1 | −44.16／4.47／12.82 |
| Noto | BA | 2,556.0 | 2,475.5 | 71.7／89.1／360.6 | 2.81／3.48／12.14 |
| Noto | AA | 2,610.5 | 3,152.7 | −1,493.2／−577.6／459.6 | −56.68／−22.52／15.09 |
| Noto | BB | 2,512.7 | 2,489.4 | −6.7／3.9／69.6 | −0.26／0.15／2.75 |
| Inter | AB | 765.7 | 763.0 | −31.9／−3.1／27.3 | −4.30／−0.40／3.53 |
| Inter | BA | 771.0 | 760.5 | −434.9／3.1／10.5 | −51.93／0.39／1.36 |
| Inter | AA | 765.8 | 775.5 | −410.7／−3.1／19.7 | −54.17／−0.44／2.55 |
| Inter | BB | 757.6 | 773.0 | −75.1／−15.4／179.7 | −9.98／−2.03／19.26 |

時間列は4プロセスの中央値。AB／BAとも基準→候補、同版は先行→後続。対応差と短縮率は個々のペアで計算した。Notoの候補が速い組はABで3/4、BAで4/4。AAには1,493.2 µsの絶対差があり、対象処理を通らないInterでも版間差が最大434.9 µsだった。親コピー削減は確認できたが、実APIの改善量はこの測定では分離できない。prepare・32pxの観測値はCSVに収録した。

## 保存データと再現

[反復値とマニフェスト](baselines/root-clip-parent-move-windows-x64/) に、本測定32プロセス・31,488反復、予備8プロセス・1,968反復、ON全区間の反復値を保存した。OFFログにはOSから取得した実引数・開始終了時刻・CPU計測・終了コードも含む。前回の子再利用版評価は別系列。[基準の固定OFF評価](RootClipFixedOff.md)

```powershell
$d = 'benchmarks/baselines/root-clip-parent-move-windows-x64'
python -B benchmarks/root_clip/fixed_pairs.py "$d/main.jsonl.gz" > main-pairs.csv
python -B benchmarks/root_clip/fixed_pairs.py "$d/pilot.jsonl.gz" > pilot-pairs.csv
python -B benchmarks/root_clip/parent_move_work.py benchmarks/baselines/root-clip-windows-x64.jsonl.gz "$d/on.jsonl.gz" "$d/depth-on.jsonl.gz"
```

固定した実行物で本測定を再現する場合は `python -B benchmarks/root_clip/fixed_off.py freeze <出力先> --comparison "$d/comparison.json" --main-only` で順序を固定し、同じ出力先と `--comparison` を指定して `main` を実行する。ONは基準の通常プローブと同じRelease設定でビルドし、`41 <SHA> "AMD Ryzen 5 3600 6-Core Processor" --stage-samples` と `--clip-depth` を収録する。[基準のビルド条件](RootClipReuse.md)
