-- Beastmaster: the size a hunter chose for all their pets (.beastmaster size 1.2). No row = normal size.
CREATE TABLE IF NOT EXISTS `beastmaster_size` (
    `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
    `size` SMALLINT UNSIGNED NOT NULL DEFAULT 100 COMMENT 'percent of the normal size',
    PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
