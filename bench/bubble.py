n = 5000
a = [0.0] * n

i = 0
while i < n:
    a[i] = float(n - i)
    i = i + 1

sorted = 0
while sorted == 0:
    sorted = 1
    i = 0
    while i < n - 1:
        if a[i] > a[i + 1]:
            tmp = a[i]
            a[i] = a[i + 1]
            a[i + 1] = tmp
            sorted = 0
        i = i + 1
print(a[0])
