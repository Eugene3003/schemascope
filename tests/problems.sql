CREATE TABLE users (
    id    INTEGER PRIMARY KEY,
    email TEXT UNIQUE
);
CREATE INDEX users_email ON users (email);   -- UNIQUE already covers this

CREATE TABLE coupons (id INTEGER PRIMARY KEY, code TEXT);

CREATE TABLE orders (
    id      INTEGER PRIMARY KEY,
    user_id INTEGER REFERENCES users(id),     -- no index
    coupon  TEXT REFERENCES coupons(code),    -- code is not unique
    shop_id INTEGER REFERENCES shops(id)      -- no such table
);
CREATE INDEX orders_by_coupon ON orders (coupon);

CREATE TABLE log (message TEXT, level);       -- no primary key, no type
