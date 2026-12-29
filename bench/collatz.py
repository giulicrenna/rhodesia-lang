def collatz(n):
    steps = 0
    while n != 1:
        if n % 2 == 0: n = n // 2
        else: n = 3 * n + 1
        steps += 1
    return steps
best = 0
i = 1
while i < 20000:
    s = collatz(i)
    if s > best: best = s
    i += 1
print(best)
