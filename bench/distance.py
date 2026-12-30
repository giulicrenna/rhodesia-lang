import math

n = 10000000
total = 0.0

i = 0
while i < n:
    x = float(i % 1000)
    y = float(i % 777)
    total = total + math.sqrt(x * x + y * y)
    i = i + 1
print(total)
