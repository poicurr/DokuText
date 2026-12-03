# 公開APIの全バイト比較

比較する2つのReleaseライブラリに同じ [parity.cpp](parity.cpp) をリンクする。各条件で shaping 済みの `DokuText::rasterizeLine`、新しい空アトラスへの `TextSystem::prepareLine` と `TextSystem::prepareText` の順に記録する。単行は前半＋後半、段落は前半＋改行＋後半。palette と foreground はAPIの既定値を使う。

| ファイル接頭辞 | フォント | 前半 | 後半 | px |
| --- | --- | --- | --- | --- |
| clip | tests/fixtures/clip.ttf | ABCDEFGH | IJKLMNOP | 32, 100, 101, 128 |
| colr | tests/fixtures/colr.ttf | ABCDEFGHIJKLMNOPQRST | UVWXYZabcdefghijklz | 32, 100, 101, 128 |
| mixed | tests/fixtures/colr.ttf | GABH | JLTU | 32, 128 |
| repeat | tests/fixtures/colr.ttf | LLLL | LLLL | 32, 128 |
| inter | fonts/Inter/static/Inter_18pt-Regular.ttf | Doku | Text | 32, 128 |
| noto | fonts/Noto_Color_Emoji/NotoColorEmoji-Regular.ttf | 😀🌈 | 🍎🚀 | 32, 128 |

出力にはグリフ画像と全アトラスページのRGBA、寸法、bearing、advance、配置、entry、rect/UV、material、診断の内容・位置、revisionを含む。更新entry、upload plan、missing glyphsについて記録するのは件数。バイナリストリーム中で数値はテキスト（浮動小数点はhexfloat）、画素は生バイト。相対フォントパスも記録するため、両実行ともこの比較ソースを含むリポジトリのルートを作業ディレクトリにする。

## Windowsで再現する

PowerShell 7、Git、tar、Python 3、Visual Studio 2026、既存のx64-windows用vcpkg依存を使用する。両版に同じ依存ディレクトリを指定する。以下の配置は実測環境のもの。依存が別の場所にある場合は先頭の2変数を合わせる。空の作業ディレクトリで始める。新しいclip fixtureを含む上表の4フォントを両実行で共有する。

```powershell
$toolchain = 'C:/dev/vcpkg/scripts/buildsystems/vcpkg.cmake'
$installed = (Resolve-Path build/vcpkg_installed).Path
$d = 'build/parity-compare'
$revisions = [ordered]@{
  old = 'c8860538cfd2f87a39c2db355d75af39dd284bf3'
  current = '3528361aff3811cb354e3d801a12e96639321c60'
}
foreach ($label in $revisions.Keys) {
  $src = (New-Item -ItemType Directory "$d/$label").FullName
  git archive --format=tar "--output=$d/$label.tar" $revisions[$label]
  if ($LASTEXITCODE) { throw 'git archive' }
  tar -xf "$d/$label.tar" -C $src
  if ($LASTEXITCODE) { throw 'tar' }
  cmake -S benchmarks/parity -B "$d/build-$label" -G 'Visual Studio 18 2026' -A x64 "-DDOKUTEXT_SOURCE_DIR=$src" "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DVCPKG_MANIFEST_INSTALL=OFF "-DVCPKG_INSTALLED_DIR=$installed" -DDOKU_TEXT_BUILD_TESTS=OFF -DDOKU_TEXT_BUILD_CLI=OFF -DDOKU_TEXT_BUILD_EXAMPLES=OFF -DDOKU_TEXT_BUILD_RASTER_BENCH=OFF -DDOKU_TEXT_ENABLE_PNG_IO=ON
  if ($LASTEXITCODE) { throw 'configure' }
  cmake --build "$d/build-$label" --config Release --target dokutext-parity
  if ($LASTEXITCODE) { throw 'build' }
  & "$d/build-$label/Release/dokutext-parity.exe" "$d/capture-$label"
  if ($LASTEXITCODE) { throw 'capture' }
}
python benchmarks/parity/compare.py "$d/capture-old" "$d/capture-current"
```

今回の2版では16ファイル、48 API結果、188,052,994 Bが全バイト一致した。ファイル名順で内容を連結したSHA-256は `f06d65e5e636235ebecbb1725385805e1c4eb8387571828f7741d4d355191f6d`。これは同一入力・同一ビルド環境での照合値。FreeType 2.14.3、HarfBuzz 14.2.1、MSVC 19.52.37029.0を使用した。

| フォント | SHA-256 |
| --- | --- |
| clip.ttf | `5ea344952e243f8821b0a0ed2030d7efd27032742e38708bfdc3145779efe4cd` |
| colr.ttf | `f8b2fde0b22d5f022a267235878cc5366035735080ed84f04fac1559d204e241` |
| Inter_18pt-Regular.ttf | `3e5f90a0138b38de4cf4d779ad78391974ea1df776b9164842bdcbb60ce383c5` |
| NotoColorEmoji-Regular.ttf | `69f216a4ec672bb910d652678301ffe3094c44e5d03276e794ef793d936a1f1d` |

不透明Radialの比較では `--radial` で別の12条件を選べる。基準 `e086da3` と候補の両方に同じ拡張fixtureを渡す。上表のcolr.ttfハッシュは拡張前のもので、既存16条件のキャプチャは拡張後も同じ全バイト照合値になった。[Radialの入力・ハッシュ・コマンド](../radial/README.md)
