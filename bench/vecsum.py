v = [0.0] * 3000
i = 0
while i < 3000:
    v[i] = i * 0.5
    i += 1
s = 0.0
i = 0
while i < 3000:
    s = s + v[i]
    i += 1
print(s)
