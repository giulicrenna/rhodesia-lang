limit = 5000000
isPrime = [0.0] * (limit + 1)

i = 2
while i <= limit:
    isPrime[i] = 1.0
    i = i + 1
isPrime[0] = 0.0
isPrime[1] = 0.0

p = 2
while p * p <= limit:
    if isPrime[p] != 0.0:
        mult = p * p
        while mult <= limit:
            isPrime[mult] = 0.0
            mult = mult + p
    p = p + 1

count = 0
i = 2
while i <= limit:
    if isPrime[i] != 0.0:
        count = count + 1
    i = i + 1
print(count)
