SDRplay API headers, version 3.15, for building the built-in SDRplay input
of WS-MAP and EME65 (qmap/sdrplayinput.cpp) without installing the API.

inc/ holds the ten sdrplay_api*.h files exactly as the SDRplay API 3.15
Windows installer puts them in C:\Program Files\SDRplay\API\inc. They are
redistributed under SDRplay's own terms, see LICENSE.txt (BSD-3-clause style
for the API, plus Mirics' license for the information).

The build takes an installed API's headers first (Windows
%ProgramFiles%\SDRplay\API\inc, Linux/macOS /usr/local/include or
/opt/homebrew/include) and these only when none is found.

Nothing else of the API is here, and nothing is linked: sdrplay_api.dll /
libsdrplay_api is loaded at run time from the user's API install, which
also runs the service (daemon) that talks to the RSP. To receive, users
install the SDRplay API from https://www.sdrplay.com/api (Windows .exe,
Linux .run, macOS .pkg), as for SDRuno.
