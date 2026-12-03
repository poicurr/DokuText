# Solid paintのsource RGB事前decode

**採用判断は採用。** 基準 `0babfe7197e8892f70b942c7073ecf6311753591`、実装 `780dd15f9b8b040c37d6a6dad63d1dd0ba2806d3`。Noto 128pxの3 APIはいずれも追加の交互測定12組すべてで短縮した。32pxの段落prepareはBA順で差がばらつき、効果は保留する。直接格納だけで済む最初のSolid描画には初回費用がある。

`blendSolid()` は解決済みRGB byteを `linearChannel()` で3個のfloatへ変換し、そのpaint内で一般合成に渡す。準備は `SolidPixels` 区間の内側。coverage、実効alpha、直接格納、byte同値判定、宛先decode、linear-lightでの演算順、最終encodeおよびalpha丸めは同じ `sourceOver()` 本体を通る。他の呼出元は必要なチャンネルだけを従来通りdecodeする。

## プローブOFFの実API時間

Windows x64、Ryzen 5 3600、単一スレッド・affinity mask 4、MSVC 19.52.37029.0、CMake Release /O2、浮動小数点設定は既定。FreeType 2.14.3、HarfBuzz 14.2.1。両版は同じベンチソースと依存を使用した。palette 0、foreground未指定。Notoは `😀🌈🍎🚀`、段落は2字目の後で改行。shaping済みの `DokuText::rasterizeLine` と、同じフォントを使用済みの `TextSystem` で空アトラスへ直接行うprepareを測った。各組・各版を別プロセスで実行し、各ケース3回ウォームアップ、41回測定。結果照合と出力はAPIの計時外。

Notoの単位はms。中央値［p10–p90］は昇順の5、21、37番目から求めた。ABとBAは版の実行順であり、表の列はどちらも基準、候補の順。

| px | API | AB 基準 | AB 候補 | BA 基準 | BA 候補 |
|---:|---|---:|---:|---:|---:|
| 128 | rasterizeLine | 3.302 [3.173–3.886] | 3.017 [2.986–3.195] | 3.191 [3.124–3.298] | 3.011 [2.969–3.092] |
| 128 | prepareLine | 4.021 [3.916–4.385] | 3.708 [3.647–3.810] | 3.860 [3.785–3.988] | 3.683 [3.613–3.809] |
| 128 | prepareText | 3.864 [3.811–4.008] | 3.706 [3.632–3.783] | 3.897 [3.825–4.005] | 3.734 [3.655–3.822] |
| 32 | rasterizeLine | 0.569 [0.542–0.611] | 0.540 [0.527–0.563] | 0.586 [0.556–0.599] | 0.557 [0.542–0.574] |
| 32 | prepareLine | 1.210 [1.171–1.311] | 1.141 [1.094–1.256] | 1.181 [1.138–1.208] | 1.155 [1.121–1.193] |
| 32 | prepareText | 1.172 [1.128–1.310] | 1.118 [1.084–1.167] | 1.132 [1.092–1.186] | 1.127 [1.091–1.180] |

### Notoだけを交互に測った追加12組

下表は組ごとに41回の中央値を比較した結果。正は短縮。両順の6組ずつを別々に集計した。

| px | API | ABの短縮率中央値・短縮組数 | BAの短縮率中央値・短縮組数 |
|---:|---|---:|---:|
| 128 | rasterizeLine | 4.80%, 6/6 | 4.83%, 6/6 |
| 128 | prepareLine | 3.28%, 6/6 | 2.94%, 6/6 |
| 128 | prepareText | 5.37%, 6/6 | 3.34%, 6/6 |
| 32 | rasterizeLine | 8.10%, 6/6 | 3.41%, 4/6 |
| 32 | prepareLine | 3.47%, 5/6 | 2.08%, 6/6 |
| 32 | prepareText | 1.29%, 6/6 | 0.22%, 3/6 |

### 対照

fixture混在は3チャンネルを余分に読むpaintが5回あり、反復LとInterはSolidを通らない。最初のAB/BAでは反復Lの128px単行prepareが両順で遅かったため、同じ実行ファイルで対照をさらに8組測った。下表は8組での短縮率中央値（%）。実際の各分布と全反復は[対照ログ](baselines/solid-decode-controls-windows-x64.jsonl.gz)に保存した。

| 入力 | px | rasterizeLine | prepareLine | prepareText |
|---|---:|---:|---:|---:|
| GABHJLTU | 32 | 1.80 | 0.20 | 0.65 |
| GABHJLTU | 128 | 0.12 | 1.13 | 0.55 |
| LLLLLLLL | 32 | 0.00 | −2.16 | −0.54 |
| LLLLLLLL | 128 | −0.21 | −0.13 | 0.60 |
| Inter DokuText | 32 | −0.43 | 0.89 | −0.61 |
| Inter DokuText | 128 | 0.05 | 0.07 | −0.45 |

反復Lの128px単行prepareは8組中4組で短縮、4組で増加し、32px単行prepareも順序によって符号が変わった。これらの差をsource decodeの効果には算入しない。

## 新規プロセスで最初に描画したSolid

fixture `h` を1字だけshapeし、同一faceで2回 `rasterizeLine`。各版・サイズ・順に41個、計328個の新規プロセスを使用した。次表は中央値［p10–p90］、単位µs。初回は基準に対して候補が4.4–6.4 µs遅い。この差には最初のラスタライズの他の仕事と環境変動も含まれる。

| px・順 | 基準1回目 | 候補1回目 | 基準2回目 | 候補2回目 |
|---|---:|---:|---:|---:|
| 32 AB | 79.5 [75.8–90.6] | 85.4 [82.9–104.6] | 5.5 [5.4–5.9] | 5.5 [5.3–5.6] |
| 32 BA | 79.6 [76.4–87.3] | 86.0 [82.6–110.6] | 5.6 [5.5–5.7] | 5.5 [5.4–8.7] |
| 128 AB | 106.4 [102.1–117.9] | 112.3 [106.3–127.7] | 23.2 [23.0–25.3] | 20.7 [20.4–21.1] |
| 128 BA | 105.1 [101.7–118.5] | 109.5 [106.3–136.2] | 23.2 [22.9–23.6] | 20.6 [20.5–34.4] |

別のON診断で初回と2回目のLUT initializer呼出数を確認した。両サイズで基準は0／0回、候補は1／0回。候補のLUT論理参照は各回3回。一般合成は両版・両サイズで0画素、直接格納は32pxで140画素、128pxで2,080画素だった。

## プローブONの仕事量

各列は1 API呼出あたりの論理回数または画素数。3つの対象APIで同じ仕事量を確認した。基準のsource decode数は旧実装で各異値chにつき1回、候補は新設の `SolidSourceDecode`。CPU命令数や物理的なLUTアクセスは未測定。

| 入力 | px | paint | clip走査 | coverage 0 | 実効α 0 | 宛先α 0 | 実効α 1 | 一般 | 同値ch | 宛先decode・再encode 各ch | source decode 基準→候補 | 実描画／空atlas追加 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Noto | 32 | 47 | 10,346 | 5,098 | 0 | 2,457 | 1,595 | 1,196 | 114 | 3,474 | 3,474 → 141 | 4／4 |
| Noto | 128 | 47 | 152,707 | 81,676 | 0 | 36,454 | 29,877 | 4,700 | 399 | 13,701 | 13,701 → 141 | 4／4 |
| fixture混在 | 32 | 5 | 1,190 | 0 | 0 | 1,120 | 54 | 16 | 48 | 0 | 0 → 15 | 8／8 |
| fixture混在 | 128 | 5 | 18,046 | 0 | 0 | 16,966 | 1,014 | 66 | 198 | 0 | 0 → 15 | 8／8 |

反復LとInterは両サイズでSolid paint・decodeとも0。実描画／追加は反復Lで1／1、Interで8／8。独立した診断ビルドの150対応ケースで、既存stageの全仕事量、分岐数、追加・ページ・upload計画数を比較した。計画後と登録済みの高水準prepareは実描画0。時間の評価には診断付きビルドを使わない。

## 正しさ

- 旧 `sourceOver()` を固定した参照と、通常経路・事前decode経路を100,352入力で比較しRGBA不一致0。coverageは全256段階、source・destination alpha各7値、各RGBチャンネルの同値・異値の8組合せ。透明でも非ゼロRGBを持つ入力を含む。
- 共有fixtureに1グリフ `p` を追加。半透明の赤にforegroundの三角形を重ね、途中のAA coverage、直接格納、一般合成、RGB同値、foregroundの切替を検査。既存のグリフIDを保存した。
- 同一比較プログラムでグリフ画像、全アトラスページRGBA、記録対象のbearing・advance・配置・entry・UV・診断等を照合した。既存32条件／96 APIと追加3条件／9 API、合計 **364,934,692 B、不一致0**。既存16条件 188,052,994 B、Radial 101,157,479 B、cluster 50,438,916 B、追加Solid 25,285,303 B。
- Windows ReleaseのON／OFFで `ColrAtlas`、`AppendPlanReuse`、`LowLevelAtlasUpdate`、`SingleGlyphCluster`、`OpaqueRadialEncoder`、新規 `SolidSourceOver` の6件はいずれもPASS、skip 0。他CPU・他コンパイラでの性能とLUT生成単体の所要時間は未測定。

## 再現と再集計

[主測定の生ログ](baselines/solid-decode-windows-x64.jsonl.gz) はOFF 240条件行（各41反復）、新規プロセス328件、ON 300条件行（各版150）。[対照の追加ログ](baselines/solid-decode-controls-windows-x64.jsonl.gz) はOFF 288条件行。次のコマンドで各条件の分布を出力し、ONの仕事量を再照合する。

```powershell
python benchmarks/solid/summarize_decode.py benchmarks/baselines/solid-decode-windows-x64.jsonl.gz
python benchmarks/solid/summarize_decode.py benchmarks/baselines/solid-decode-controls-windows-x64.jsonl.gz
```

以下はPowerShell 7、リポジトリルートから空の作業先へ再生成する例。両版の実行時に同じ拡張後の `tests/fixtures/colr.ttf`（SHA-256 `29531ec8a38425d7f5acd7db7d137a36e4fe939b8eea5bd4d1394630f4e1cea8`）を使う。Noto、Inter、clip.ttfは[公開API比較](parity/README.md)に記載のフォントを使用する。

```powershell
$d = "$PWD/build/solid-repro"
$rev = @{base='0babfe7197e8892f70b942c7073ecf6311753591'; new='780dd15f9b8b040c37d6a6dad63d1dd0ba2806d3'}
$common = @('-G','Visual Studio 18 2026','-A','x64',
  '-DCMAKE_TOOLCHAIN_FILE=C:/dev/vcpkg/scripts/buildsystems/vcpkg.cmake',
  '-DVCPKG_MANIFEST_INSTALL=OFF',"-DVCPKG_INSTALLED_DIR=$PWD/build/vcpkg_installed",
  '-DDOKU_TEXT_BUILD_TESTS=ON','-DDOKU_TEXT_BUILD_RASTER_BENCH=ON')
foreach ($v in 'base','new') {
  foreach ($mode in 'OFF','ON') {
    $src = "$d/src-$v-$mode"
    git worktree add --detach $src $rev[$v]
    Copy-Item benchmarks/RasterBench.cpp "$src/benchmarks/"
    if ($mode -eq 'ON') {
      git -C $src apply "$PWD/benchmarks/solid/branch-counts.patch"
      cmake -S $src -B "$d/$v-ON" @common -DDOKU_TEXT_RASTER_PROBES=ON
      cmake --build "$d/$v-ON" --config Release --target DokuTextRasterBench
    } else {
      cmake -S benchmarks/parity -B "$d/$v-OFF" @common "-DDOKUTEXT_SOURCE_DIR=$src" -DDOKU_TEXT_RASTER_PROBES=OFF
      cmake --build "$d/$v-OFF" --config Release --target dokutext-parity dokutext/DokuTextRasterBench
    }
  }
}
(Get-Process -Id $PID).ProcessorAffinity = [IntPtr]4
$cpu = 'AMD Ryzen 5 3600 6-Core Processor'
python benchmarks/solid/measure_decode.py $d $cpu "$d/main.jsonl.gz"
python benchmarks/solid/measure_decode.py $d $cpu "$d/controls.jsonl.gz" --controls
foreach ($suite in 'existing','radial','clusters','solid') {
  $options = @()
  if ($suite -ne 'existing') { $options += "--$suite" }
  foreach ($v in 'base','new') {
    & "$d/$v-OFF/Release/dokutext-parity.exe" "$d/capture-$v-$suite" @options
  }
  python benchmarks/parity/compare.py "$d/capture-base-$suite" "$d/capture-new-$suite" @options
}
```

初回LUTの診断はタイミング測定後に、それぞれのONソースに `benchmarks/solid/first-lut.patch` を追加適用してベンチを再ビルドする。各版のON実行ファイルを `3 <版SHA> <CPU> --first-solid-32` と `--first-solid-128` で個別に起動すれば、描画ごとのLUT生成・参照・直接格納・一般合成の回数が得られる。
