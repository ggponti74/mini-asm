$ENV:Path += ";D:\Windows\Git;D:\Windows\Git\bin;D:\Windows\mingw64\bin"

Set-Alias -Name make -Value mingw32-make.exe

git config --global user.email "ggponti74@hotmail.com"
git config --global user.name "ggponti74"

git config --global --add safe.directory D:/Repos/mini-asm
git config --global --add safe.directory D:/Repos/mini-os
