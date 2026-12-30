n = 10000000
s = 0.0
i = 0
while i < n:
    term = 1.0 / (2 * i + 1)
    if i % 2 == 0:
        s = s + term
    else:
        s = s - term
    i = i + 1
print(s * 4.0)
