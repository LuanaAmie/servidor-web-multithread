# Servidor Web Multithread

Projeto de Sistemas Operacionais implementado em C com POSIX threads.

## Como compilar
```bash
make
```

Ou:
```bash
gcc -Wall -Wextra -pthread servidor_web_multithread.c -o servidor
```

## Como executar
```bash
./servidor 8080 4 ./www
```

Parametros:
- `8080`: porta do servidor.
- `4`: quantidade de threads trabalhadoras.
- `./www`: pasta dos arquivos HTML estaticos.

## Como testar
```bash
curl http://localhost:8080/
curl http://localhost:8080/nao-existe.html
```

## Teste com 100 conexoes simultaneas
```bash
seq 1 100 | xargs -n1 -P100 -I{} curl -s http://localhost:8080/ > /dev/null
```

## O que foi implementado
- Socket TCP com `socket`, `bind`, `listen` e `accept`.
- Thread principal atuando como dispatcher.
- Pool fixo de threads trabalhadoras.
- Fila circular de conexoes.
- Sincronizacao com mutex e variaveis de condicao.
- Servico de arquivos HTML estaticos.
- Respostas HTTP 200, 400, 403, 404, 405 e 500.
- Log de acesso em `access.log`.
