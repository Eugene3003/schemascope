CREATE TABLE "Ta ""ble"([col umn] INTEGER, `x;y` TEXT DEFAULT ';--', "a.b" CHECK ("a.b" <> "none"));
CREATE VIEW "v w" AS SELECT [col umn] FROM "Ta ""ble";
CREATE TRIGGER "g g" AFTER UPDATE OF `x;y` ON "Ta ""ble" WHEN new."a.b" > 0 BEGIN
    UPDATE "Ta ""ble" SET `x;y` = 'é -- ;' WHERE rowid = old.rowid; END;
-- a comment /* with */ parts
