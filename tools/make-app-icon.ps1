[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'assets\branding\diet-pdf-app-icon-v1.png'
$destination = Join-Path $root 'src\app.ico'
$previewDirectory = Join-Path $root 'assets\branding\icon-sizes'
New-Item -ItemType Directory -Force -Path $previewDirectory | Out-Null
Add-Type -AssemblyName System.Drawing
$original = [System.Drawing.Bitmap]::new($source)
$images = [System.Collections.Generic.List[byte[]]]::new()
$sizes = @(16,20,24,32,40,48,64,128,256)
try {
    # Trim transparent export padding; the artwork itself is never redrawn.
    $left=$original.Width; $top=$original.Height; $right=-1; $bottom=-1
    for($y=0; $y -lt $original.Height; $y++) {
        for($x=0; $x -lt $original.Width; $x++) {
            if($original.GetPixel($x,$y).A -ge 32) {
                $left=[Math]::Min($left,$x); $top=[Math]::Min($top,$y)
                $right=[Math]::Max($right,$x); $bottom=[Math]::Max($bottom,$y)
            }
        }
    }
    if($right -lt $left -or $bottom -lt $top) { throw 'The icon source has no visible pixels.' }
    $sourceRectangle=[System.Drawing.Rectangle]::new($left,$top,$right-$left+1,$bottom-$top+1)
    foreach($size in $sizes) {
        $bitmap=[System.Drawing.Bitmap]::new($size,$size,[System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $graphics=[System.Drawing.Graphics]::FromImage($bitmap)
        $memory=[System.IO.MemoryStream]::new()
        try {
            $graphics.Clear([System.Drawing.Color]::Transparent)
            $graphics.CompositingMode=[System.Drawing.Drawing2D.CompositingMode]::SourceCopy
            $graphics.CompositingQuality=[System.Drawing.Drawing2D.CompositingQuality]::HighQuality
            $graphics.InterpolationMode=[System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $graphics.PixelOffsetMode=[System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
            $padding=[Math]::Max(1,[Math]::Round($size*0.05))
            $scale=($size-2*$padding)/[double][Math]::Max($sourceRectangle.Width,$sourceRectangle.Height)
            $width=[Math]::Max(1,[int][Math]::Round($sourceRectangle.Width*$scale))
            $height=[Math]::Max(1,[int][Math]::Round($sourceRectangle.Height*$scale))
            $target=[System.Drawing.Rectangle]::new([int][Math]::Floor(($size-$width)/2),[int][Math]::Floor(($size-$height)/2),$width,$height)
            $graphics.DrawImage($original,$target,$sourceRectangle,[System.Drawing.GraphicsUnit]::Pixel)
            $bitmap.Save($memory,[System.Drawing.Imaging.ImageFormat]::Png)
            $images.Add($memory.ToArray())
            $bitmap.Save((Join-Path $previewDirectory ('diet-pdf-'+$size+'.png')),[System.Drawing.Imaging.ImageFormat]::Png)
        } finally { $memory.Dispose(); $graphics.Dispose(); $bitmap.Dispose() }
    }
} finally { $original.Dispose() }

# Windows 10 and 11 support PNG-compressed 32-bit images in ICO resources.
$stream=[System.IO.File]::Open($destination,[System.IO.FileMode]::Create,[System.IO.FileAccess]::Write)
$writer=[System.IO.BinaryWriter]::new($stream)
try {
    $writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]$sizes.Count)
    $offset=6+16*$sizes.Count
    for($n=0; $n -lt $sizes.Count; $n++) {
        $dimension=if($sizes[$n] -eq 256){[byte]0}else{[byte]$sizes[$n]}
        $writer.Write($dimension);$writer.Write($dimension)
        $writer.Write([byte]0);$writer.Write([byte]0)
        $writer.Write([uint16]1);$writer.Write([uint16]32)
        $writer.Write([uint32]$images[$n].Length);$writer.Write([uint32]$offset)
        $offset+=$images[$n].Length
    }
    foreach($bytes in $images){$writer.Write($bytes)}
} finally { $writer.Dispose();$stream.Dispose() }

# Contact sheet is only a QA preview of the actual encoded icon frames.
$sheet=[System.Drawing.Bitmap]::new(576,250)
$g=[System.Drawing.Graphics]::FromImage($sheet)
$font=[System.Drawing.Font]::new('Segoe UI',10)
try {
    $g.Clear([System.Drawing.Color]::White)
    $darkBrush=[System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(34,34,34))
    try{$g.FillRectangle($darkBrush,0,125,576,125)}finally{$darkBrush.Dispose()}
    $g.InterpolationMode=[System.Drawing.Drawing2D.InterpolationMode]::NearestNeighbor
    $g.PixelOffsetMode=[System.Drawing.Drawing2D.PixelOffsetMode]::Half
    $column=0
    foreach($size in @(16,20,24,32,40,48)) {
        $bitmap=[System.Drawing.Bitmap]::new((Join-Path $previewDirectory ('diet-pdf-'+$size+'.png')))
        try {
            $display=[Math]::Min(80,$size*3)
            $x=$column*96+[int](96-$display)/2
            $g.DrawImage($bitmap,[System.Drawing.Rectangle]::new($x,12,$display,$display))
            $g.DrawImage($bitmap,[System.Drawing.Rectangle]::new($x,137,$display,$display))
            $g.DrawString(($size.ToString()+' px'),$font,[System.Drawing.Brushes]::Black,$column*96+22,99)
            $g.DrawString(($size.ToString()+' px'),$font,[System.Drawing.Brushes]::White,$column*96+22,224)
        } finally {$bitmap.Dispose()}
        $column++
    }
    $sheet.Save((Join-Path $root 'assets\branding\diet-pdf-icon-qa.png'),[System.Drawing.Imaging.ImageFormat]::Png)
} finally {$font.Dispose();$g.Dispose();$sheet.Dispose()}

[pscustomobject]@{Icon=$destination;Sizes=$sizes;Bytes=(Get-Item -LiteralPath $destination).Length;Sha256=(Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()} | ConvertTo-Json
