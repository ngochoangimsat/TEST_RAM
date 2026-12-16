from PIL import Image, ImageDraw

SIZE = 512
img = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
d = ImageDraw.Draw(img)

# 1. Rounded square background
pad = 24
d.rounded_rectangle([pad, pad, SIZE - pad, SIZE - pad], radius=96,
                    fill=(20, 30, 48, 255), outline=(56, 86, 128, 255), width=8)

# 2. RAM PCB (horizontal DIMM stick)
pcb_x0, pcb_y0 = 64, 150
pcb_x1, pcb_y1 = 448, 340
d.rounded_rectangle([pcb_x0, pcb_y0, pcb_x1, pcb_y1], radius=16,
                    fill=(24, 134, 86, 255), outline=(44, 180, 118, 255), width=5)

# Side retention notches
d.ellipse([pcb_x0 - 10, 225, pcb_x0 + 14, 255], fill=(20, 30, 48, 255))
d.ellipse([pcb_x1 - 14, 225, pcb_x1 + 10, 255], fill=(20, 30, 48, 255))

# 3. Gold contact pins along bottom edge
pin_y0, pin_y1 = 316, 344
num_pins = 18
pin_w = 11
gap = (pcb_x1 - pcb_x0 - 44 - num_pins * pin_w) / (num_pins - 1)
for i in range(num_pins):
    if i == 9:
        continue  # DDR key notch gap
    px = int(pcb_x0 + 22 + i * (pin_w + gap))
    d.rounded_rectangle([px, pin_y0, px + pin_w, pin_y1], radius=3, fill=(246, 190, 62, 255))

# Key notch cutout
notch_x = int(pcb_x0 + 22 + 9 * (pin_w + gap))
d.rounded_rectangle([notch_x - 2, 314, notch_x + pin_w + 2, 348], radius=4, fill=(20, 30, 48, 255))

# 4. 4 DRAM IC chips on the PCB
chip_w = 64
chip_h = 104
chip_y0 = 182
chip_gap = 20
start_cx = (SIZE - (4 * chip_w + 3 * chip_gap)) // 2
for i in range(4):
    cx0 = start_cx + i * (chip_w + chip_gap)
    cx1 = cx0 + chip_w
    d.rounded_rectangle([cx0, chip_y0, cx1, chip_y0 + chip_h], radius=8,
                        fill=(26, 32, 44, 255), outline=(80, 96, 120, 255), width=3)
    # Subtle chip label/line
    d.rectangle([cx0 + 12, chip_y0 + 20, cx1 - 12, chip_y0 + 26], fill=(70, 86, 110, 255))
    d.rectangle([cx0 + 12, chip_y0 + 36, cx1 - 24, chip_y0 + 42], fill=(55, 68, 90, 255))

# 5. Diagnostic Check Badge (bottom-right)
bx, by, br = 392, 384, 78
d.ellipse([bx - br - 6, by - br - 6, bx + br + 6, by + br + 6], fill=(20, 30, 48, 255))
d.ellipse([bx - br, by - br, bx + br, by + br], fill=(0, 200, 145, 255), outline=(140, 255, 220, 255), width=5)

# Crisp white checkmark inside badge
pts = [(bx - 36, by + 2), (bx - 10, by + 28), (bx + 40, by - 26)]
d.line(pts, fill=(255, 255, 255, 255), width=18, joint="curve")

img.save(r"F:\TEST_RAM\src\app_icon.png")

ico_sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (256, 256)]
img.save(r"F:\TEST_RAM\src\app.ico", format="ICO", sizes=ico_sizes)
print("Generated app_icon.png and app.ico")
