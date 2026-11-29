set -e; export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
T=/root/OpenOrbis-PS4-Toolchain/PS4Toolchain; export OO_PS4_TOOLCHAIN=$T
W=/root/ps4-tailscale-app; rm -rf $W; mkdir -p $W; cd $W
cp -r $T/samples/hello_world/sce_sys $T/samples/hello_world/sce_module .
mkdir -p ps4-tailscale-app assets/misc
echo "$MAINC" | base64 -d > ps4-tailscale-app/main.c
cp /root/ps4-tailscale-build/src/out/ps4/tailscale-ps4.elf assets/misc/
python3 - <<'PY'
from PIL import Image, ImageDraw
W=512; im=Image.new("RGB",(W,W),(20,20,24)); d=ImageDraw.Draw(im)
r=46; gap=140; off=W//2-gap
for i in range(3):
  for j in range(3):
    c=(255,255,255) if (i==1 or (j==1 and i==2)) else (90,90,100)
    x=off+j*gap; y=off+i*gap; d.ellipse([x-r,y-r,x+r,y+r],fill=c)
im.save("sce_sys/icon0.png")
PY
sed -e 's/^TITLE .*/TITLE       := Tailscale/' -e 's/^VERSION .*/VERSION     := 1.02/' -e 's/^LIBS .*/LIBS        := -lc -lkernel -lc++ -lSceSystemService/' -e 's/^TITLE_ID .*/TITLE_ID    := BLZT00001/' \
    -e 's/^CONTENT_ID .*/CONTENT_ID  := IV0000-BLZT00001_00-TAILSCALEPS40000/' \
    -e 's/^ASSETS .*/ASSETS      := assets\/misc\/tailscale-ps4.elf/' \
    $T/samples/hello_world/Makefile > Makefile
make 2>&1 | tail -5
ls -l *.pkg; sha256sum *.pkg assets/misc/tailscale-ps4.elf
