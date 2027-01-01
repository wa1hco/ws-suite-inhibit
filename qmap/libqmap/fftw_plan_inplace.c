/* In-place FFTW plan through a single buffer (WSJT-X af14baf74):
   Fortran callers would otherwise pass the same array to two dummies. */

#include <fftw3.h>

fftwf_plan wsjt_fftwf_plan_dft_1d_inplace(int length, fftwf_complex *buffer,
                                          int direction, int flags)
{
  return fftwf_plan_dft_1d(length, buffer, buffer, direction, flags);
}
