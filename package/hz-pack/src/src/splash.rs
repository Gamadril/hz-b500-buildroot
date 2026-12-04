//! HZ-B500 boot splash (SD partition 2), the format of hz-b500-splash.h:
//! a 512-byte header (magic "HB5SPL01", version 1, 1024x600, stride 4096,
//! format 1 = little-endian ARGB8888, pixel bytes, pixel CRC32, enabled 1,
//! header CRC32 over bytes 0..40), then the pixels (B, G, R, A per pixel).

use crate::checksum::{get_u32, put_u32};
use std::fs;
use std::path::Path;

const WIDTH: usize = 1024;
const HEIGHT: usize = 600;
const HEADER: usize = 512;

/// CRC32, reflected polynomial 0xedb88320 (same as hz_splash_crc).
fn crc32(data: &[u8]) -> u32 {
    let mut crc = !0u32;
    for &b in data {
        crc ^= u32::from(b);
        for _ in 0..8 {
            crc = (crc >> 1) ^ (0xedb8_8320 & 0u32.wrapping_sub(crc & 1));
        }
    }
    !crc
}

/// Uncompressed 24/32-bit 1024x600 BMP -> opaque BGRA pixels, top row first.
fn bmp_pixels(bmp: &[u8]) -> Result<Vec<u8>, String> {
    if bmp.len() < 54 || &bmp[0..2] != b"BM" {
        return Err("not a BMP file".into());
    }
    let offset = get_u32(bmp, 10) as usize;
    let width = get_u32(bmp, 18) as i32;
    let height = get_u32(bmp, 22) as i32;
    let bpp = usize::from(u16::from_le_bytes([bmp[28], bmp[29]]));
    let compression = get_u32(bmp, 30);
    if width != WIDTH as i32 || height.unsigned_abs() as usize != HEIGHT {
        return Err(format!("BMP is {width}x{}, need {WIDTH}x{HEIGHT}", height.abs()));
    }
    if !(bpp == 24 || bpp == 32) || compression != 0 {
        return Err("BMP must be uncompressed 24 or 32 bit".into());
    }
    let stride = (WIDTH * bpp).div_ceil(32) * 4;
    if offset + stride * HEIGHT > bmp.len() {
        return Err("BMP pixel data is truncated".into());
    }
    let mut out = Vec::with_capacity(WIDTH * HEIGHT * 4);
    for y in 0..HEIGHT {
        // Positive height: bottom-up rows.
        let row = if height > 0 { HEIGHT - 1 - y } else { y };
        let line = &bmp[offset + row * stride..];
        for x in 0..WIDTH {
            let p = &line[x * bpp / 8..];
            out.extend_from_slice(&[p[0], p[1], p[2], 0xff]);
        }
    }
    Ok(out)
}

fn splash(pixels: &[u8]) -> Vec<u8> {
    let mut out = vec![0u8; HEADER];
    out[0..8].copy_from_slice(b"HB5SPL01");
    for (offset, value) in [
        (8, 1),
        (12, WIDTH as u32),
        (16, HEIGHT as u32),
        (20, WIDTH as u32 * 4),
        (24, 1),
        (28, pixels.len() as u32),
        (32, crc32(pixels)),
        (36, 1),
    ] {
        put_u32(&mut out, offset, value);
    }
    let header_crc = crc32(&out[0..40]);
    put_u32(&mut out, 40, header_crc);
    out.extend_from_slice(pixels);
    out
}

pub fn convert_file(bmp: &Path, output: &Path) -> Result<(), String> {
    let data = fs::read(bmp).map_err(|e| format!("{}: {e}", bmp.display()))?;
    let pixels = bmp_pixels(&data).map_err(|e| format!("{}: {e}", bmp.display()))?;
    fs::write(output, splash(&pixels)).map_err(|e| format!("{}: {e}", output.display()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn header_matches_hz_splash_header_valid() {
        // 24-bit bottom-up BMP, first stored row = bottom line = blue
        let stride = WIDTH * 3;
        let mut bmp = vec![0u8; 54 + stride * HEIGHT];
        bmp[0..2].copy_from_slice(b"BM");
        put_u32(&mut bmp, 10, 54);
        put_u32(&mut bmp, 18, WIDTH as u32);
        put_u32(&mut bmp, 22, HEIGHT as u32);
        bmp[28] = 24;
        bmp[54] = 0xff; // B of pixel (0, bottom row)
        let out = splash(&bmp_pixels(&bmp).unwrap());

        assert_eq!(crc32(b"123456789"), 0xcbf4_3926); // standard check value
        assert_eq!(out.len(), HEADER + WIDTH * HEIGHT * 4);
        assert_eq!(get_u32(&out, 40), crc32(&out[0..40]));
        assert_eq!(get_u32(&out, 32), crc32(&out[HEADER..]));
        let bottom_left = HEADER + (HEIGHT - 1) * WIDTH * 4;
        assert_eq!(&out[bottom_left..bottom_left + 4], &[0xff, 0, 0, 0xff]);
        assert_eq!(&out[HEADER..HEADER + 4], &[0, 0, 0, 0xff]);
    }
}
