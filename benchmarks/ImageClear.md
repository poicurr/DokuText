# COLRv1の描画先に対する重複clear

Noto 4字・128pxの実APIで再現した短縮を根拠に、3箇所の透明clear削除を採用する。fixture混在では3箇所を合わせた効果を測り、GroupInit・CompositeInit単独のAPI寄与はUNKNOWNとする。

基準Aは `c7b43cafb348d37020181e163961a9e278dca0d7`、候補Bは `ac62aa3849ca37bc925a87316d8f9019f8266897`。製品差分は `ColrV1Renderer.cpp` のRootImage・GroupInit・CompositeInitに各1行の削除。`Bitmap::resize()` は寸法を設定し、所有するRGBA配列に `assign(bufferSize, 0)` する。領域を再使用する場合も全成分がゼロになる。従来のclearは各画素に同じ4 byteを再度書いていた。[実装差分](https://github.com/poicurr/DokuText/compare/c7b43cafb348d37020181e163961a9e278dca0d7...ac62aa3849ca37bc925a87316d8f9019f8266897)

## ONで分離した時間と仕事量

まず基準版の診断ビルドで同一呼び出しのresizeとclearを別々に囲んだ。以下はshaping済み `DokuText::rasterizeLine` 1回当たりの集計。回数・Bは削除したclearの値で、同じ呼び出しのresizeも同じ回数・寸法。子区間は各41反復のp10／中央値／p90（µs）。右端の親区間は子プローブを入れていない通常ONの別測定（中央値、µs）。resizeにはバッファ確保が必要な場合の費用と全面ゼロ初期化が含まれる。各区間の分布は独立に集計した。

| 入力 | px | 区間 | 回数 | RGBA論理B | resize | clear | 通常の親 A→B |
|---|---:|---|---:|---:|---|---|---|
| Noto | 32 | RootImage | 4 | 20,744 | 0.9/1.0/1.5 | 5.1/5.2/5.7 | 6.2→1.0 |
| Noto | 128 | RootImage | 4 | 331,904 | 5.6/80.0/105.1 | 82.6/87.6/112.4 | 163.6→78.0 |
| fixture混在 | 32 | RootImage | 6 | 9,600 | 0.5/0.8/1.1 | 2.5/2.6/2.7 | 3.2→0.8 |
| fixture混在 | 32 | GroupInit | 3 | 4,800 | 0.2/0.3/0.5 | 1.2/1.3/1.5 | 1.6→0.3 |
| fixture混在 | 32 | CompositeInit | 1 | 1,600 | 0.0/0.1/0.2 | 0.4/0.4/0.5 | 0.5→0.1 |
| fixture混在 | 128 | RootImage | 6 | 142,296 | 21.3/25.6/32.5 | 34.8/35.0/36.9 | 64.0→28.6 |
| fixture混在 | 128 | GroupInit | 3 | 71,148 | 6.0/11.1/13.9 | 17.4/17.4/18.9 | 29.1→11.7 |
| fixture混在 | 128 | CompositeInit | 1 | 23,716 | 0.4/0.5/7.1 | 5.8/5.8/5.9 | 10.8→5.7 |
| 反復L | 32 | RootImage | 1 | 1,600 | 0.0/0.1/0.2 | 0.4/0.4/0.5 | 0.6→0.1 |
| 反復L | 128 | RootImage | 1 | 23,716 | 0.4/0.5/7.1 | 5.8/5.8/7.2 | 8.0→0.5 |

Interは両サイズ・全3区間で0回・0 B。Notoと反復LのGroupInit・CompositeInitも0。fixture混在は32pxで計10回・16,000 B、128pxで計10回・237,160 Bの再書込みを省く。親区間の論理Bはどちらの版も対象画像サイズを数える。実メモリ帯域・allocation回数は未計測。診断用の親と子を含め、分離測定した反復値はログに保存した。

通常ONは150条件・4,524組の全stageでcalls・pixels・論理B・最大寸法が一致し、追加・ページ・upload計画数も一致。実描画・paint・FreeTypeのload/render・MaskCopy・clipの仕事量を維持した。Noto 128pxのshaped rasterは実描画4、paint訪問102、MaskCopyは48回・170,523 B。登録済み・計画後の高水準prepareは実描画0、後者は計画で保持した画像を新規追加する。低水準prepareの更新用ページコピーは0 B、段落snapshotはアトラス全ページを所有する。

## OFFの実API

Windows x64、AMD Ryzen 5 3600、単一スレッド・affinityマスク4、MSVC 19.52.37029.0、Release /O2、FreeType 2.14.3、HarfBuzz 14.2.1。全実行で同一のフォント・ベンチを使用。palette 0、foreground未指定。4入力はいずれも32・128px、単行は `GABHJLTU`、`LLLLLLLL`、`DokuText`、`😀🌈🍎🚀`。段落入力は各文字列の中間に改行を入れた。各条件はウォームアップ3回・測定41回。rasterはshaping済み、単行・段落prepareはフォント準備済みの空アトラス。

最初に全24条件をAB、BAの順で測った。Noto 128pxのp10／中央値／p90（ms）は以下の通り。各列はプロセス実行順。全入力と追加測定の分布は圧縮ログから展開できる。

| Noto 128px | AB 基準 | AB 候補 | BA 候補 | BA 基準 |
|---|---|---|---|---|
| rasterizeLine | 2.853/2.940/3.076 | 2.769/2.860/3.058 | 2.775/2.856/2.962 | 2.845/2.938/3.065 |
| prepareLine | 3.519/3.614/3.740 | 3.460/3.531/3.670 | 3.468/3.528/3.683 | 3.545/3.595/3.768 |
| prepareText | 3.577/3.626/3.730 | 3.497/3.579/3.786 | 3.488/3.578/3.795 | 3.556/3.642/3.826 |

### 版順と同版対照

初回はInterのprepareにも数%の差があり、fixture 128pxのprepareLineは順序で符号が変わった。このため各入力の同版対照を追加した。測定単位は新しいプロセス2個で1組。奇数ブロックはAB・AA・BA・BB、偶数は逆順で計8ブロック。表のAB／BAは組ごとの短縮率 `100 × (1 − B中央値 / A中央値)` の中央値と候補が速かった組数。AA／BBは同じ版での絶対変動率の中央値。初回AB・BAと追加8ブロックの全反復を保存した。

| 入力 | px | API | AB %（組数） | BA %（組数） | AA変動 % | BB変動 % |
|---|---:|---|---:|---:|---:|---:|
| fixture | 32 | rasterizeLine | 1.96 (7/8) | 1.52 (7/8) | 0.88 | 1.37 |
| fixture | 32 | prepareLine | -0.48 (3/8) | -1.82 (3/8) | 3.10 | 2.27 |
| fixture | 32 | prepareText | 0.20 (4/8) | 1.24 (5/8) | 0.98 | 1.13 |
| fixture | 128 | rasterizeLine | 1.99 (7/8) | 2.00 (6/8) | 0.49 | 0.87 |
| fixture | 128 | prepareLine | 3.69 (7/8) | 2.27 (6/8) | 1.50 | 0.74 |
| fixture | 128 | prepareText | 1.14 (7/8) | 2.15 (6/8) | 0.91 | 0.60 |
| 反復L | 32 | rasterizeLine | 0.28 (5/8) | 0.28 (5/8) | 0.55 | 0.18 |
| 反復L | 32 | prepareLine | 0.54 (5/8) | -2.29 (1/8) | 2.72 | 4.18 |
| 反復L | 32 | prepareText | 0.42 (4/8) | -1.33 (2/8) | 1.98 | 1.09 |
| 反復L | 128 | rasterizeLine | 0.09 (5/8) | 0.03 (4/8) | 0.51 | 0.37 |
| 反復L | 128 | prepareLine | 1.08 (5/8) | -0.87 (3/8) | 1.61 | 1.63 |
| 反復L | 128 | prepareText | 0.17 (4/8) | 0.05 (4/8) | 3.75 | 1.45 |
| Inter | 32 | rasterizeLine | 0.03 (4/8) | -0.08 (4/8) | 1.66 | 1.08 |
| Inter | 32 | prepareLine | 0.04 (4/8) | 0.04 (5/8) | 2.47 | 1.15 |
| Inter | 32 | prepareText | -0.10 (4/8) | 0.43 (5/8) | 1.06 | 1.04 |
| Inter | 128 | rasterizeLine | 0.09 (4/8) | -0.08 (4/8) | 0.71 | 2.02 |
| Inter | 128 | prepareLine | -0.08 (4/8) | -0.75 (3/8) | 1.96 | 1.84 |
| Inter | 128 | prepareText | 1.44 (5/8) | 1.83 (6/8) | 1.03 | 2.19 |
| Noto | 32 | rasterizeLine | 1.24 (6/8) | -0.89 (3/8) | 2.95 | 2.42 |
| Noto | 32 | prepareLine | -0.23 (4/8) | 3.19 (7/8) | 1.79 | 1.45 |
| Noto | 32 | prepareText | 0.93 (6/8) | 2.75 (5/8) | 2.91 | 1.77 |
| Noto | 128 | rasterizeLine | 2.69 (8/8) | 3.91 (8/8) | 1.15 | 1.55 |
| Noto | 128 | prepareLine | 3.79 (8/8) | 3.88 (8/8) | 1.57 | 0.47 |
| Noto | 128 | prepareText | 2.36 (7/8) | 4.58 (7/8) | 1.09 | 1.00 |

Noto 128pxは3 APIとも初回・追加の両順で短縮し、追加測定では各順8組中7～8組で候補が速かった。fixture 128pxのprepareLineも追加測定の両順で同版対照を上回ったが、初回ABは0.4%遅かった。fixtureのrasterは短縮傾向があり、128pxでは約2%とInterの同版変動に近い。fixtureのprepareTextにもInterの版間差と重なる値がある。これらを独立した採用根拠に含めない。32pxおよび反復Lの実API効果は未確定。冷起動と他CPU・コンパイラでの実API性能は未測定。

## 画素・メタデータ・所有権

同一の比較ドライバで `existing` 16条件・188,052,994 B、`radial` 12条件・101,157,479 B、`clusters` 4条件・50,438,916 B、`solid` 3条件・25,285,303 Bを照合した。計35条件・105 API、364,934,692 Bで不一致0。グリフ画像・全アトラスページの全RGBA、寸法、配置、bearing、advance、entry、UV、material、診断・revisionが比較範囲。更新entry・upload plan・missing glyphはドライバが記録する件数を照合した。[比較方法](parity/README.md)

Windows ReleaseのOFFと通常ONで対象7件が各7合格・0失敗・0 skip。ColrAtlasTestの空・範囲外outline、透明域、部分的に描いたグループの兄弟paint、Composite、最上位ClipBox適用順とAA境界を含む。SingleGlyphClusterTestの独立した所有画像、AppendPlanReuseTestの計画再利用、LowLevelAtlasUpdateTestのsnapshot寿命、およびGlyphMaskCopy・OpaqueRadialEncoder・SolidSourceOverが合格した。

## 再集計・再現

[圧縮JSONL](baselines/image-clear-windows-x64.jsonl.gz)はrunごとにSHA・環境・入力・41個のAPI反復値を持つ。ONは全stageの仕事量・中央値と、今回の親・子区間の反復値も保持する。`diag-on` は分離計測、`base-on` と `new-on` は通常計測。`off-ブロック-順序-slot` のslotは0始まり。ブロック0が初回。再集計時は150条件の仕事量・キャッシュ契約、子区間と親区間の処理量も再照合する。

```powershell
$log = 'benchmarks/baselines/image-clear-windows-x64.jsonl.gz'
python -B benchmarks/image_clear_results.py $log > distributions.csv
python -B benchmarks/image_clear_results.py $log --pairs > pairs.csv
```

ビルドは[基準版の手順](MaskCopy.md#再集計再測定)の2つのSHAを本報告のA/Bに設定する。両版の独立した通常ONとOFF、およびAから作った分離計測用ONを作成する。分離用のソースだけに [split.patch](image_clear/split.patch) を `git apply` する。作業ディレクトリは共通のリポジトリルート。実フォントの識別子とパスは[比較入力一覧](parity/README.md)、使用したcolr.ttfのSHA-256は `29531ec8a38425d7f5acd7db7d137a36e4fe939b8eea5bd4d1394630f4e1cea8`。初めに分離用ONを実行し、その後に通常版を比較する。

```powershell
(Get-Process -Id $PID).ProcessorAffinity = [IntPtr]4
$cpu = 'AMD Ryzen 5 3600 6-Core Processor'
& $splitExe 41 $baseSha $cpu --stage-samples  # diag-on.jsonl
& $onExe 41 $sha $cpu --stage-samples        # base-on.jsonl または new-on.jsonl
& $offExe 41 $sha $cpu --solid-apis          # 上記の各順・slotに1プロセス
```

各標準出力を対応するrun名の `.jsonl` に保存し、`python -B benchmarks/image_clear_results.py $log --pack <出力ディレクトリ>` で圧縮ログを再生成できる。
