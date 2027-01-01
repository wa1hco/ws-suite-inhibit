subroutine zaptx(dd,k0,k)

! Blank the samples recorded while WS was transmitting.
!
! dd is datcom's d4, which the caller sizes at MAX_NSMAX (commons.h). The
! declared bound here was NMAX=60*96000, the 96 kHz baseline, so above
! baseline every Tx mute that reached past t=45 s tripped -fbounds-check
! (on in Release) and killed the program. The address arithmetic never
! depended on NMAX -- two rows, column major -- so only the declaration
! was wrong. DL1SUZ 2026-11-01, 128 kHz, Q65-30B second period:
!   Index '7233244' of dimension 2 of array 'dd' outside of expected
!   range (5760000:1)                           ! 7233244 = 56.5 s
! 7233244 is where the arrival-time placement in soundin.cpp puts k after
! bridging the ~26 s in which the bridge sends no IQ during his Tx; before
! that fix k only ever advanced by received samples and stayed under the
! old bound in a lossy minute.

  use qmap_params, only: MAX_NSMAX, nsmax_active

  real dd(2,MAX_NSMAX)
  integer ia,ib

  ia=max(k0+1,1)
  ib=min(k,nsmax_active)
  if(ib.ge.ia) dd(1:2,ia:ib)=0.

  return
end subroutine zaptx
