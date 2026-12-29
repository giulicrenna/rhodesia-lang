---
title: RabbitAPI
layout: default
parent: Standard Library
---

# RabbitAPI

HTTP/JSON APIs in the style of FastAPI (`libs/rabbitapi/`).

```rhodesia
include rabbitapi

map: Item = model({name: field("str", min_length: 2), price: field("float", ge: 0)})

@post("/items", body: Item, status: 201)
fun create_item(map: item) -> map {
    return item
}

@get("/items/{item_id}")
fun read_item(int: item_id, str: q = "") -> map {
    return {item_id: item_id, q: q}
}

run(port: 8000)
```

## Interactive docs (Swagger)

`run()` serves Swagger UI at `/docs` and the OpenAPI 3.0 document at
`/openapi.json`, built from the routes, parameters, models and `bearer_auth`.

```rhodesia
api_info(title: "Store", version: "1.0.0", description: "...")
```

Both URLs are public: `@before` hooks and `bearer_auth` do not apply to them.
`api_info(docs_url: "")` turns them off; `docs_url:` also moves `/docs`
elsewhere. Swagger UI ships with the library (`openapi/static/`), so the page works offline. Models appear under **Schemas** with the name of the variable passed as `body:` or `response_model:`.

## Routes

`@get`, `@post`, `@put`, `@patch`, `@delete`, `@head` and `@options` take the
path, `status:`, `router:` and `tags:`; all but `head` and `options` also take
`response_model:`, and `post`, `put` and `patch` take `body:`.
`@route("METHOD", path)` covers anything else.

A router groups routes under a prefix and a section of `/docs`:

```rhodesia
map: users = router(prefix: "/users", tags: "users")

@get("/{user_id}", router: users)      // GET /users/{user_id}
fun read_user(int: user_id) -> map {
    return {user_id: user_id}
}
```

Registering the same method and path twice, an unsupported parameter type, a
path that does not start with `/` or an invalid model stops the program with a
message, before serving.

## Parameters

| Handler parameter | Value |
|---|---|
| Name that appears in the path (`{item_id}`) | Path parameter |
| `record` | The request |
| `map` or `arr` | JSON body, validated when the route has a model |
| `int`, `float64`, `str`, `bool` | Query parameter; required unless it has a default |

A value that does not convert, a missing parameter or an invalid body answers
422 with `{"detail": [{"loc": [...], "msg": "..."}]}`.

## Models

`model({field: type, ...})`. A type is `str`, `int`, `float`, `bool`, `map`,
`arr` (optional with a `?` suffix), another model or `list_of(type)`.
`field(type, ...)` adds `required:`, `default:`, `ge:`, `le:`, `min_length:`,
`max_length:` and `choices:`. String lengths count bytes.

```rhodesia
map: Address = model({city: "str", zip: "str?"}, name: "Address")

map: User = model({
    name: field("str", min_length: 2),
    home: Address,
    work: field(Address, required: false),
    past: field(list_of(Address), max_length: 3)
})
```

`name:` titles a model nested inside another one in `/docs`; without it the
title is `Parent_field`.

A route with `body:` validates it even when the handler only takes the request,
and the handler sees it **without the fields the model does not declare**.
`body: list_of(User)` expects an array and an `arr` parameter. Errors locate the
value: `["body", "past", 0, "city"]`.

## Response models

`response_model:` filters what the handler returns to the declared fields, so
internal data such as a password is not sent by accident, and documents the
response. A value that does not fit answers 500 and is logged. Responses built
with `json_response` and the like are sent as they are.

```rhodesia
map: UserOut = model({name: "str"})

@get("/users", response_model: list_of(UserOut))
fun list_users() -> arr {
    return users
}
```

## Responses

The returned value is sent as JSON. To send something else return
`json_response(content, status:, headers:)`, `text_response(content)`,
`html_response(content)` or `redirect(url, status:)`. Errors are raised with
`throw http_error(status, detail)`; any other exception answers 500.

## Request

A `record` parameter receives
`{method, path, query, headers, body, json, bad_json, params, state}`. Header
names are lowercase; `state` is a map for passing data from middleware.

## Middleware

| | |
|---|---|
| `@before` | `fun(record: req)`; `throw` to reject |
| `@after` | `fun(record: req, record: res)`; modify `res.headers` |
| `cors(origin:)` | CORS headers |
| `bearer_auth(token, prefix:)` | 401 without the token on paths under `prefix` |

## Running, testing and calling

| | |
|---|---|
| `run(port:, log:, max_requests:, workers:, timeout:)` | Serve over HTTP |
| `test_request(method, path, data:, headers:)` | Same pipeline without a socket |
| `fetch(method, url, data:, headers:, timeout:)` | Call an API over HTTP |

The last two return `{status, ok, headers, body, json}`.

### Concurrency

Each connection runs on its own [thread](thread.md), up to `workers:` (32) at a
time. Handlers overlap while they wait for the network or `datetime.sleep`, so a
slow query or a call to another API does not stop the rest. They do not overlap
while computing: a CPU-heavy route still makes the others wait. Between two
blocking calls a handler owns the globals, so no locks are needed.

One request per connection; no HTTPS. On Windows call the server as
`127.0.0.1`: `localhost` tries IPv6 first and adds about 200 ms.

### Timeouts

`run(timeout: 5)` is the time a client has to send its request. `fetch(...,
timeout: 30.0)` is the time for the whole call; on expiry it raises an error that
`try`/`catch` can handle. `0` disables either one. There is no limit on how long
a handler runs.

### Logs

```
2026-01-15 10:32:07 INFO  127.0.0.1 "GET /users" 200 0.2ms
2026-01-15 10:32:09 WARN  127.0.0.1 "POST /users" 422 0.3ms {"detail":[...]}
2026-01-15 10:32:11 ERROR GET /report: division by zero
```

4xx are `WARN` and include the response body; 5xx are `ERROR`, preceded by the
cause. `run(log: false)` turns off the request lines, not the errors.

## Tests

`ctest --test-dir build` runs `tests/rabbitapi/` with both engines.

## Modules

| Folder in `libs/rabbitapi/` | Responsibility |
|---|---|
| `routing/` | Decorators, routers, route table and path matching |
| `handling/` | Parameter injection and request dispatch |
| `http/` | Request, responses, errors and headers |
| `schema/` | Models and validation |
| `middleware/` | `before`/`after`, CORS and authentication |
| `openapi/` | API metadata, OpenAPI document and Swagger UI |
| `server/`, `client/`, `testing/` | `run`, `fetch`, `test_request` |
| `core/` | Shared helpers and logging |

## Examples

[examples/13_rabbitapi](https://github.com/giulicrenna/rhodesia-lang/tree/main/examples/13_rabbitapi).
