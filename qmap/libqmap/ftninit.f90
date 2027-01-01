subroutine ftninit(alld)

! alld: the folder of all_qmap.txt with a trailing slash, or blank for the
! work folder. Instance 1 keeps it in the data folder, beside the wide-mode
! decodes and wsmap.log, where single-instance users look for it (Uwe).
  use timer_impl, only: init_timer !,fini_timer, limtrace
  use, intrinsic :: iso_c_binding, only: C_NULL_CHAR
  use FFTW3
  character*(*) alld
  character*1 appd
  character addpfx*8
  common/pfxcom/addpfx

  lu=8
  call init_timer('./timer.out')
  
  appd='.'
  addpfx='    '
  if(len_trim(alld).gt.0) then
     open(12,file=trim(alld)//'all_qmap.txt',status='unknown',position='append')
  else
     open(12,file=appd//'/all_qmap.txt',status='unknown',position='append')
  endif
  open(17,file=appd//'/red.dat',status='unknown')
!  open(19,file=appd//'/livecq.txt',status='unknown')

  return
end subroutine ftninit
