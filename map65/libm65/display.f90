module display_mod
  implicit none
contains

subroutine display(nkeep, ftol)
  use stdout_channel_mod, only: write_stdout
  use iso_fortran_env, only: real64
  use indexx_mod, only: indexx
  implicit none

  ! Arguments
  integer, intent(in) :: nkeep
  real,    intent(in) :: ftol

  ! Parameters
  ! 2026-11-03: was 400/400. A busy contest fills 20 min of history past 400
  ! lines; only the OLDEST 400 were read and the newest were cut off the file
  ! on every pass, so new decodes stopped showing in Messages (OK1DIX).
  ! MX holds the lines plus one blank separator per frequency group.
  integer, parameter :: MAXLINES = 4000
  integer, parameter :: MX       = 2*MAXLINES + 2
  integer, parameter :: MAXCALLS = 500

  ! Locals
  integer         :: indx(MAXLINES), indx2(MX)
  character(len=83)  :: line(MAXLINES), line2(MX), line3(MX)
  save line, line2, line3        !~1.7 MB: static, not on the decoder thread's stack
  character(len=63)  :: out, out0
  character(len=3)   :: cfreq0
  character(len=12)  :: callsign, callsign0
  ! N6NU 2026-05-24: bumped 12 ? 18 to carry the 5-char ndf (signed
  ! Hz offset within kHz) alongside cfreq0 in the "&" bandmap line.
  ! The C++ overlay handler (mainwindow.cpp processStdOut) reads
  ! both fields and places the tick at nkHz + ndf/1000 instead of
  ! integer kHz, which was up to ±500 Hz off on signals with
  ! non-zero ndf.
  ! N6NU 2026-07-13: bumped 18 -> 49 to also carry the raw decoded
  ! message text (line3(k)(48:75), 28 chars -- covers both q65b.F90's
  ! 28-char msg0 and map65a.f90's shorter 22-char "decoded", padded
  ! with trailing spaces either way) plus the trailing 2-char cmode
  ! marker (line3(k)(81:82), "#A/#B/#C" for JT65 or ":A/:B/:C" for
  ! Q65 -- same position in both write(26,1014) formats), so the
  ! BandMap click-to-work handler can extract a grid square AND set
  ! the right mode the same way the waterfall overlay parser already
  ! does, instead of only ever falling back to the CALL3.TXT lookup.
  ! 2026-11-02: 49 was 6 short of the 55 the line needs (3+5+1+12+2+1+28+1+2), so
  ! the cmode marker was always cut off and every BandMap click went out as Q65,
  ! switching WS from JT65 to Q65 (SM4GGC).
  character(len=55)  :: freqcall(MAXCALLS)

  real            :: freqkHz(MAXLINES)
  integer         :: utc(MAXLINES), utc2(MX), utcz
  real(real64)    :: f0

  character(len=83)  :: livecq2, livecq3
  character(len=128) :: linenew
  character(len=64)  :: linenew2

  integer :: io_status
  integer :: ndf, nh, nm
  integer :: i, j, j0, k, k3, kz
  integer :: nz, nage, iage, nquad
  integer :: i0, i1, i2, len, nc, m, nstart
  integer :: ntot, nskip

  ! Initialize some scalars/arrays defensively
  out0      = ' '
  cfreq0    = ' '
  callsign0 = ' '
  freqcall  = '                  '

  !------------------ Read and filter valid lines ---------------------
  rewind(26)
  nz = 0
  ntot = 0
  do
     read(26,1010,end=5)
     ntot = ntot + 1
  enddo
5 rewind(26)
  nskip = max(ntot - MAXLINES, 0)   !Too many: skip the oldest, keep the newest
  do i = 1, nskip
     read(26,1010)
  enddo

  do i = 1, MAXLINES
     read(26,1010,end=10) line(i)
1010 format(a83)
     read(line(i),1020,iostat=io_status) f0, ndf, nh, nm
1020 format(f8.3,i5,25x,i3,i2)

     if (io_status /= 0) cycle

     utc(i)     = 60*nh + nm
     freqkHz(i) = 1000.d0*(f0 - 144.d0) + 0.001d0*ndf
  enddo
  read(26,1010,end=10)        !Exactly MAXLINES left: reach EOF, so new lines append
  
10 backspace(26)
  nz = i -1
  utcz = utc(nz)
  nz=nz-1
  if (nz < 1) return
  nquad = max(nkeep/4, 3)
  do i = 1, nz
     nage = utcz - utc(i)
     if (nage < 0) nage = nage + 1440
     iage = nage / nquad
     write(line(i)(79:80),1021) iage
1021 format(i2)
  enddo

  nage = utcz - utc(1)
  if (nage < 0) nage = nage + 1440
  if (nage > nkeep .or. nskip > 0) then     !Also drop the skipped oldest lines
     do i = 1, nz
        nage = utcz - utc(i)
        if (nage < 0) nage = nage + 1440
        if (nage <= nkeep) go to 20
     enddo
20   i0 = i
     nz = nz - i0 + 1
     rewind(26)
     endfile(26)          ! empty it first, or the aged-out tail stays and is read back
     backspace(26)
     if (nz < 1) return
     do i = 1, nz
        j = i + i0 - 1
        line(i)    = line(j)
        utc(i)     = utc(j)
        freqkHz(i) = freqkHz(j)
        write(26,1022) line(i)
1022    format(a83)
     enddo
  endif

  flush(26)
  call indexx(freqkHz, nz, indx)

  nstart = 1
  k3     = 0
  k      = 1
  m      = indx(1)

  if (m < 1 .or. m > MAXLINES) then
     write(linenew,'(A,1X,I0,1X,I0)') 'Error in display.f90:', nz, m
     call write_stdout(trim(linenew)//new_line('a'))
     m = 1
  endif
  line2(1) = line(m)
  utc2(1)  = utc(m)
  do i = 2, nz
     j0 = indx(i-1)
     j  = indx(i)
     if (freqkHz(j) - freqkHz(j0) > 2.0*ftol) then
        if (nstart == 0) then
           k = k + 1
           line2(k) = ""
           utc2(k)  = -1
        endif
        kz = k
        if(nstart.eq.1) then
           call indexx(float(utc2(1:kz)), kz, indx2)
           k3=0
        do k = 1, kz
           k3 = min(k3+1, MX)
           line3(k3) = line2(indx2(k))
        enddo
        nstart = 0
        else
           call indexx(float(utc2(1:kz)),kz,indx2)
           do k=1,kz
              k3=min(k3+1,MX)
              line3(k3)=line2(indx2(k))
           enddo
        endif
        k= 0
     endif
     if (i == nz) then
        k = k + 1
        line2(k) = ""
        utc2(k)  = -1
     endif
     k = k + 1
     line2(k) = line(j)
     utc2(k)  = utc(j)
     j0=j
  enddo
  kz = k
  call indexx(float(utc2(1:kz)), kz, indx2)
  do k = 1, kz
     k3 = min(k3+1, MX)
     line3(k3) = line2(indx2(k))
  enddo

  rewind 19
  rewind 20
  cfreq0='   '
  nc = 0
  callsign0='            '
  do k = 1, k3
     out = line3(k)(1:13)//line3(k)(28:31)//line3(k)(39:45)// &
           line3(k)(35:38)//line3(k)(46:80)
     livecq2 = line3(k)
     if (out(6:8) /= '   ') then
        cfreq0 = out(6:8)

! Suppress listing duplicate (same time, decoded message, and frequency)
        if (out(19:22) /= out0(19:22) .or. out(31:55) /= out0(31:55) .or. &
            out(6:8) /= out0(6:8)) then
           livecq3 = out(1:61)//' '//livecq2(23:27)//' '//livecq2(79:83)
           write(linenew,'("@",A)') trim(livecq3)
           call write_stdout(trim(linenew)//new_line('a'))
           out0 = out
        endif

        i1 = index(out(31:), ' ')
        callsign = out(i1+31:)
        i2 = index(callsign, ' ')
        if (i2 > 1) callsign(i2:) = '            '
! A beacon sends "CALL LOCATOR" (GB3VHF JO01EH): its call is the first word,
! not the second (G8EOH, 2026-11-21)
        if (i1 >= 4 .and. i1 <= 12 .and. is_locator(callsign)) then
           if (out(31:30+i1-1) /= 'CQ' .and. out(31:30+i1-1) /= 'QRZ' .and. &
               out(31:30+i1-1) /= 'DE') then
              callsign = out(31:30+i1-1)
              i2 = i1
           endif
        endif
        if (callsign /= '            ' .and. callsign /= callsign0) then
           len = i2 - 1
           if (len < 0) len = 6
           if (len >= 3) then
              if (nc < MAXCALLS) nc = nc + 1
              freqcall(nc) = cfreq0//line3(k)(9:13)//' '//callsign//line3(k)(79:80)//' '//line3(k)(48:75)//' '//line3(k)(81:82)
              callsign0=callsign
           endif
        endif
        if (callsign /= '            ' .and. callsign == callsign0) then
           if (nc > 0 .and. nc <= MAXCALLS) then
              freqcall(nc) = cfreq0//line3(k)(9:13)//' '//callsign//line3(k)(79:80)//' '//line3(k)(48:75)//' '//line3(k)(81:82)
           endif
        endif
     endif
  enddo

if(nc.lt.MAXCALLS) nc=nc+1
freqcall(nc)='                  '

if(nc.lt.MAXCALLS) nc=nc+1
freqcall(nc)='                  '

if (nc+1 <= MAXCALLS) freqcall(nc+1) = '                  '
if (nc+2 <= MAXCALLS) freqcall(nc+2) = '                  '


  do i = 1, nc
     write(linenew2,'("&",A)') trim(freqcall(i))
     call write_stdout(trim(linenew2)//new_line('a'))
  enddo

end subroutine display

! AA00 or AA00aa, letters A-R, the subsquare A-X (upper case)
logical function is_locator(w)
  character(len=*), intent(in) :: w
  integer :: n
  n = len_trim(w)
  is_locator = .false.
  if (n /= 4 .and. n /= 6) return
  if (w(1:1) < 'A' .or. w(1:1) > 'R' .or. w(2:2) < 'A' .or. w(2:2) > 'R') return
  if (w(3:3) < '0' .or. w(3:3) > '9' .or. w(4:4) < '0' .or. w(4:4) > '9') return
  if (n == 6) then
     if (w(5:5) < 'A' .or. w(5:5) > 'X' .or. w(6:6) < 'A' .or. w(6:6) > 'X') return
  endif
  is_locator = .true.
end function is_locator

end module display_mod
