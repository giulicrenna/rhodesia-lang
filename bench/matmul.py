def matmul(n):
    A = [[(i + j) * 0.5 for j in range(n)] for i in range(n)]
    B = [[(i - j) * 0.25 for j in range(n)] for i in range(n)]
    C = [[0.0] * n for _ in range(n)]
    for i in range(n):
        for j in range(n):
            acc = 0.0
            for k in range(n):
                acc = acc + A[i][k] * B[k][j]
            C[i][j] = acc
    s = 0.0
    for i in range(n):
        for j in range(n):
            s = s + C[i][j]
    return s

print(matmul(350))
