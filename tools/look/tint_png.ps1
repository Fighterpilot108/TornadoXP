# Multiply a baked colour atlas (sRGB PNG with alpha) by a linear-light tint, in place of a re-bake.
# Exact for our impostor bakes: their colour is albedo x AO, so scaling the albedo = scaling the texels.
#   .\tint_png.ps1 <in.png> <out.png> <r> <g> <b>      e.g. 0.42 0.45 0.52
param([string]$In, [string]$Out, [double]$R, [double]$G, [double]$B)
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @"
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
public static class Tint {
    static double ToLin(double c) { return c <= 0.04045 ? c / 12.92 : Math.Pow((c + 0.055) / 1.055, 2.4); }
    static double ToSrgb(double c) { return c <= 0.0031308 ? 12.92 * c : 1.055 * Math.Pow(c, 1 / 2.4) - 0.055; }
    public static void Run(string src, string dst, double r, double g, double b) {
        // per-channel lookup tables (GDI+ memory order is B, G, R, A)
        byte[][] lut = new byte[3][];
        double[] k = { b, g, r };
        for (int c = 0; c < 3; ++c) {
            lut[c] = new byte[256];
            for (int i = 0; i < 256; ++i) {
                double v = ToSrgb(Math.Min(1.0, ToLin(i / 255.0) * k[c]));
                lut[c][i] = (byte)Math.Max(0, Math.Min(255, (int)(v * 255 + 0.5)));
            }
        }
        using (var bmp = new Bitmap(src)) {
            var rect = new Rectangle(0, 0, bmp.Width, bmp.Height);
            var data = bmp.LockBits(rect, ImageLockMode.ReadWrite, PixelFormat.Format32bppArgb);
            int n = data.Stride * bmp.Height;
            byte[] px = new byte[n];
            Marshal.Copy(data.Scan0, px, 0, n);
            for (int i = 0; i < n; i += 4)
                for (int c = 0; c < 3; ++c) px[i + c] = lut[c][px[i + c]];
            Marshal.Copy(px, 0, data.Scan0, n);
            bmp.UnlockBits(data);
            bmp.Save(dst, ImageFormat.Png);
        }
    }
}
"@
[Tint]::Run((Resolve-Path $In).Path, [IO.Path]::GetFullPath($Out), $R, $G, $B)
Write-Host "tinted $In -> $Out by $R $G $B"
