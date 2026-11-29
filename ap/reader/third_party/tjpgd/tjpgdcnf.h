/*----------------------------------------------*/
/* TJpgDec System Configurations R0.03          */
/*----------------------------------------------*/

#define JD_SZBUF        512
/* Specifies size of stream input buffer */

/*
 * 本工程用 RGB888 输出。
 *
 * 这份 R0.03 的 JD_FORMAT==2（Grayscale）分支在 jd_mcu_output() 里没有把
 * MCU 的 Y 分量搬进 workbuf，outfunc 拿到的会是未初始化数据。RGB888 是
 * 上游实际测试过的路径，灰度由调用方按 BT.601 亮度公式转换，因此这里
 * 固定用 0，不启用 2。
 *   0: RGB888 (24-bit/pix)
 *   1: RGB565 (16-bit/pix)
 *   2: Grayscale (8-bit/pix)  -- 本版本不可用，见上
 */
#define JD_FORMAT       0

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
