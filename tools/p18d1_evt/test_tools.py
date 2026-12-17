"""Synthetic checker tests only. No bench evidence is generated."""
from copy import deepcopy
from decimal import Decimal
import unittest

import quote
import scope


class FixtureTest(unittest.TestCase):
    def setUp(self):
        self.src=quote.read(quote.BASE/'首件准备'/'普通版询价空表.csv')
        self.q=deepcopy(self.src)
        for row in self.q:
            row.update(百板单价='1',报价日期='2026-12-17',报价来源='synthetic')
        self.scope=quote.read(quote.BASE/'首件准备'/'屏侧时序空表.csv')
        for row in self.scope:
            v=row['下界'] or row['上界']
            if row['单位']=='Hz':
                v=row['上界']
            row.update(实测最小=v,实测最大=v,绝对不确定度='0',波形记录编号='synthetic')

    def test_complete(self):
        self.assertFalse(scope.check(self.scope))
        self.assertEqual(quote.quote(self.q,self.src,'百板单价')[:2],(Decimal(410),[]))
        self.assertEqual(len(quote.quote(self.q,self.src,'千板单价')[1]),161)

    def test_scope(self):
        self.assertTrue(scope.check(self.scope[:-1]))
        self.assertTrue(scope.check(self.scope+self.scope[:1]))
        for i in range(len(self.scope)):
            for col,v in [('实测最大','NaN'),('实测最小',''),('绝对不确定度','-1'),
                          ('波形记录编号',''),('单位','x'),('绝对不确定度','1')]:
                case=self.scope.copy()
                case[i]={**case[i],col:v}
                self.assertTrue(scope.check(case),(i,col,v))

    def test_quotes(self):
        for col,v in [('百板单价','0'),('百板单价','NaN'),('S单板','-3'),
                      ('报价日期','invalid'),('位号','duplicate')]:
            case=self.q.copy()
            case[0]={**case[0],col:v}
            with self.assertRaises(ValueError):
                quote.quote(case,self.src,'百板单价')


if __name__=='__main__':
    unittest.main()
