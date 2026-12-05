/*----------------------------------------------*/
/* TJpgDec System Configurations R0.03          */
/*----------------------------------------------*/

#define JD_SZBUF        512
/* Specifies size of stream input buffer */

/*
 * 本工程只需要亮度：reader 的 JPEG 通路直接要 8-bit 灰度。
 *
 * JD_FORMAT==2 让 tjpgd 只把 Y 分量搬进 workbuf，跳过 Cb/Cr 的 IDCT 和
 * RGB888 转换，调用方也不再按 BT.601 从 RGB 反算亮度。jd_mcu_output()
 * 的灰度分支已补齐（包括 1/2、1/4、1/8 缩放和右/下裁边）。
 *   0: RGB888 (24-bit/pix)
 *   1: RGB565 (16-bit/pix)
 *   2: Grayscale (8-bit/pix)
 */
#define JD_FORMAT       2

#define JD_USE_SCALE    1
/* Switches output descaling feature.
/  0: Disable
/  1: Enable
*/

#define JD_TBLCLIP      1
/* Use table conversion for saturation arithmetic. A bit faster, but increases 1 KB of code size.
/  0: Disable
/  1: Enable
*/

#define JD_FASTDECODE   2
/* Optimization level
/  0: Basic optimization. Suitable for 8/16-bit MCUs.
/  1: + 32-bit barrel shifter. Suitable for 32-bit MCUs.
/  2: + Table conversion for huffman decoding (wants 6 << HUFF_BIT bytes of RAM)
*/
