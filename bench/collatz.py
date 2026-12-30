limit = 300000
best = 1
bestLen = 1

start = 2
while start < limit:
    n = start
    length = 1
    while n != 1:
        if n % 2 == 0:
            n = n >> 1
        else:
            n = 3 * n + 1
        length = length + 1
    if length > bestLen:
        bestLen = length
        best = start
    start = start + 1
print(best)
