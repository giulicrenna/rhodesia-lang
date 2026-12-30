width = 600
height = 600
maxIter = 300
escaped = 0

y = 0
while y < height:
    x = 0
    while x < width:
        cx = x * 4.0 / width - 2.0
        cy = y * 4.0 / height - 2.0
        zx = 0.0
        zy = 0.0
        iter = 0
        while iter < maxIter:
            if zx * zx + zy * zy >= 4.0:
                break
            nx = zx * zx - zy * zy + cx
            zy = 2.0 * zx * zy + cy
            zx = nx
            iter = iter + 1
        if iter == maxIter:
            escaped = escaped + 1
        x = x + 1
    y = y + 1
print(escaped)
