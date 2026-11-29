set pagination off
set print thread-events off
set disable-randomization off
tbreak Game.Application.cpp:7753
commands
silent
set {unsigned char}($rbp-0xc444) = 0
tbreak *_ZN4demoW4gameW11application11TurboLarbin22frameRenderedOverview_Ev
commands
silent
tbreak *_ZN2pPW6engineW3app19PanCameraController13setOrthoScaleEf
commands
silent
set $xmm0.v4_float[0] = 0.02188888889
printf "P1 pitch: %.9f\n", $xmm0.v4_float[0]
tbreak *_ZN2pPW6engineW3app19PanCameraController9translateERKN5mango4math6VectorIfLi3EEEb
commands
silent
set ((float*)$rsi)[0] = 35.087
set ((float*)$rsi)[1] = 26.986
printf "P1 origin: %.4f %.4f\n", ((float*)$rsi)[0], ((float*)$rsi)[1]
continue
end
continue
end
continue
end
continue
end
run
